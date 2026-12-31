#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "game_session_loopback.hpp"
#include "eawr/campaign/stayout_orders.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/mp_roster.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "../../src/sim/galactic/checkpoint_fields_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace galactic_test;
namespace campaign = eawr::campaign;
namespace tactical = eawr::sim::tactical;
namespace cp = eawr::checkpoint;
namespace lockstep = eawr::testing::lockstep;
namespace math = eawr::sim::math;
using eawr::testing::result_code_colon::take;
void check(eawr::core::Result<void> result) { eawr::testing::must(std::move(result)); }

void seeded_controller_ties() {
    tactical::TacticalSetup original;
    original.seed = 12345;
    original.players = {{1, 1, 1, 1}};
    original.campaign.emplace();
    original.controllers.emplace();
    original.controllers->factions = {{1, tactical::FactionController::humans}};
    for (std::uint32_t seat = 1; seat <= 4; ++seat)
        original.controllers->seats.push_back({{seat}, 1, galactic::SeatKind::human, true});
    for (std::uint64_t id = 1; id <= 32; ++id) {
        tactical::UnitState unit; unit.entity_id = id; unit.owner = 1; unit.type_id = 1;
        original.units.push_back(unit);
    }
    tactical::EconomyRules economy;
    auto first = original;
    check(tactical::split_initial_controllers(first, economy));
    for (std::uint32_t seat = 1; seat <= 4; ++seat)
        expect(std::count_if(first.units.begin(), first.units.end(), [seat](const auto& unit) {
            return unit.controller_seat.value == seat;
        }) == 8, "equal roots are dealt evenly");
    auto reversed = original;
    std::reverse(reversed.units.begin(), reversed.units.end());
    check(tactical::split_initial_controllers(reversed, economy));
    expect(first == reversed, "seeded split is independent of input order");
    auto changed = original; ++changed.seed;
    check(tactical::split_initial_controllers(changed, economy));
    expect(std::any_of(first.units.begin(), first.units.end(), [&](const auto& unit) {
        return unit.controller_seat != changed.units[static_cast<std::size_t>(unit.entity_id - 1)].controller_seat;
    }), "different seeds change equal-root assignments");
    expect(std::any_of(first.units.begin(), first.units.end(), [](const auto& unit) {
        return unit.controller_seat.value != (unit.entity_id - 1) % 4 + 1;
    }), "equal-root assignments do not follow entity-ID order");
}

galactic::GalacticSetup setup(bool coop = false, std::uint32_t members = 1) {
    galactic::SyntheticGalaxyOptions options; options.planets = 8; options.players = 4;
    options.fleets_per_player = 1; options.members_per_fleet = members; options.debug_commands = true;
    auto result = galactic::synthetic_galaxy(options); result.seats.clear();
    for (std::uint32_t seat = 1; seat <= 8; ++seat) {
        const auto side = coop || seat <= 4 ? 1U : 2U;
        result.seats.push_back({{seat}, side, galactic::SeatKind::human, seat - 1, true, side});
    }
    for (std::uint32_t player = 1; player <= 4; ++player)
        result.seats.push_back({{8 + player}, player, galactic::SeatKind::ai, 0, player > (coop ? 1U : 2U), 0});
    result.seat_control.emplace();
    result.seat_control->teams.push_back({1, {1}, false});
    if (!coop) result.seat_control->teams.push_back({2, {5}, true});
    for (std::uint32_t player = 1; player <= 4; ++player)
        result.seat_control->controllers.push_back({player, player <= (coop ? 1U : 2U) ? galactic::FactionControl::human : galactic::FactionControl::ai,
            galactic::FactionControl::ai, {1, 2}, {3, 4, 5}});
    return result;
}
// `sides` human versus sides (players 1..sides, one seat each) and one AI faction, with the seat policy a roster derives:
// one team row per side, every faction listed once.
galactic::GalacticSetup n_sides_setup(std::uint32_t sides, bool with_seat_policy, std::uint32_t members = 1) {
    galactic::SyntheticGalaxyOptions options; options.planets = 16; options.players = sides + 1;
    options.fleets_per_player = 1; options.members_per_fleet = members; options.debug_commands = true; options.human_sides = sides;
    auto result = galactic::synthetic_galaxy(options);
    if (!with_seat_policy) return result;
    result.seat_control.emplace();
    for (std::uint32_t side = 1; side <= sides; ++side) result.seat_control->teams.push_back({side, {side}, false});
    for (std::uint32_t player = 1; player <= sides + 1; ++player)
        result.seat_control->controllers.push_back({player, player <= sides ? galactic::FactionControl::human : galactic::FactionControl::ai,
            galactic::FactionControl::ai, {}, {}});
    return result;
}
galactic::MpRoster n_sides_roster(std::uint32_t sides) {
    galactic::MpRoster roster; roster.campaign = "Synthetic"; roster.difficulty = "Normal";
    for (std::uint32_t player = 1; player <= sides + 1; ++player) {
        galactic::MpRosterPlayer row; row.player = player; row.faction_id = player; row.faction = "Faction" + std::to_string(player);
        if (player > sides) row.ai_configuration = {1};
        roster.players.push_back(std::move(row));
    }
    for (std::uint32_t side = 1; side <= sides; ++side) {
        roster.seats.push_back({{side}, side, galactic::SeatKind::human, side - 1, true, side});
        roster.teams.push_back({side, {side}, false});
    }
    roster.seats.push_back({{sides + 1}, sides + 1, galactic::SeatKind::ai, 0, true, 0});
    return roster;
}
bool refused_with(const eawr::core::Result<void>& result, const std::string_view text) {
    return !result && result.error().message.find(text) != std::string::npos;
}
// #8071: up to galactic_max_human_sides versus sides, one faction each; the seat cap is the only bound above that.
void human_side_caps() {
    for (const std::uint32_t sides : {3U, 4U, static_cast<std::uint32_t>(galactic::galactic_max_human_sides)}) {
        const auto label = std::to_string(sides) + " sides: ";
        expect(static_cast<bool>(galactic::validate_setup(n_sides_setup(sides, false))), label + "a synthetic galaxy validates");
        auto config = n_sides_setup(sides, true);
        expect(static_cast<bool>(galactic::validate_setup(config)), label + "a seat policy with a team row per side validates");
        auto missing = config; missing.seat_control->teams.pop_back();
        expect(refused_with(galactic::validate_setup(missing), "seat policy must list every human side and faction once"),
            label + "a side without its seat-policy team row is refused by the seat-policy rule");
        galactic::GalacticReplay replay; replay.setup = config;
        expect(take(galactic::parse_replay(take(galactic::write_replay(replay)))) == replay, label + "the setup round trips through a replay");
        const auto roster = n_sides_roster(sides);
        expect(static_cast<bool>(galactic::validate_mp_roster(roster)), label + "the multiplayer roster validates");
        auto without_lead = roster; without_lead.teams.pop_back();
        expect(refused_with(galactic::validate_mp_roster(without_lead), "every human side needs exactly one lead entry"),
            label + "a roster side without a lead entry is refused");
        auto shared_faction = roster; shared_faction.seats[sides - 1].player = 1;
        expect(!galactic::validate_mp_roster(shared_faction), label + "two sides cannot hold one faction");
    }
    const auto cap = static_cast<std::uint32_t>(galactic::galactic_max_human_sides);
    // A side needs a seat, so at the cap every human holds a side of its own: a second seat on one side is a ninth human.
    auto crowd = n_sides_setup(cap, false);
    crowd.seats.push_back({{cap + 2}, 1, galactic::SeatKind::human, cap + 1, true, 1});
    expect(refused_with(galactic::validate_setup(crowd), "human seats"), "a second seat on a side at the side cap (nine humans) is refused");
    auto crowd_roster = n_sides_roster(cap);
    crowd_roster.seats.push_back({{cap + 2}, 1, galactic::SeatKind::human, cap + 1, true, 1});
    expect(!galactic::validate_mp_roster(crowd_roster), "a roster with nine humans is refused");
}
// `all_members`: every fleet member is a deployed unit (the join cases split them); otherwise only the first, as the
// older cases build their own extra members.
campaign::ConflictRecord conflict(const galactic::GalacticSetup& config, std::uint32_t defender = 3, bool all_members = false) {
    auto galaxy = take(galactic::GalacticSession::create(config));
    campaign::ConflictRecord record; record.id = galaxy.next_entity_id(); record.planet = config.planets.front().id;
    record.invader = 1; record.defender = defender; record.tactical.content_identity = config.content_identity;
    record.tactical.first_free_entity_id = record.id + 20;
    record.tactical.players = {{1, 1, 1, 1}, {defender, defender, defender, 1}};
    for (const auto& fleet : config.fleets) if (fleet.owner == 1 || fleet.owner == defender) {
        for (const auto& member : fleet.members) {
            if (!all_members && &member != &fleet.members.front()) break;
            record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
            record.tactical.units.push_back(unit);
        }
    }
    for (const auto& seat : config.seats) if (seat.active && (seat.player == 1 || seat.player == defender))
        record.seats.push_back({seat.seat_id, seat.player});
    return record;
}
tactical::TacticalContent content(const campaign::ConflictRecord& record) {
    tactical::TacticalContent value;
    if (record.tactical.campaign) { value.economy.campaign = true; value.economy.players = record.tactical.campaign->players; }
    if (record.tactical.campaign) for (const auto& reserve : record.tactical.campaign->reserves)
        if (std::none_of(value.economy.campaign_population.begin(), value.economy.campaign_population.end(),
            [&](const auto& row) { return row.first == reserve.type; }))
            value.economy.campaign_population.emplace_back(reserve.type, 1);
    std::sort(value.economy.campaign_population.begin(), value.economy.campaign_population.end());
    for (const auto& force : record.forces) {
        tactical::DurabilityProfile row; row.type_id = force.type; row.max_hull = math::Fixed::from_raw(100 * math::Fixed::scale);
        if (std::none_of(value.durability.profiles.begin(), value.durability.profiles.end(), [&](const auto& p) { return p.type_id == row.type_id; }))
            value.durability.profiles.push_back(row);
    }
    std::sort(value.durability.profiles.begin(), value.durability.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    return value;
}
galactic::TacticalLayerCommand input(const campaign::ConflictRecord& record, tactical::PlayerCommand command) {
    tactical::TacticalReplay replay; replay.setup.players = record.tactical.players;
    replay.final_tick_count = 1; replay.commands.push_back(std::move(command));
    const auto bytes = take(tactical::write_replay(replay));
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {record.id, bytes[start + 20], std::vector<std::uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end())};
}
cp::GameLoadOptions load_options() {
    cp::GameLoadOptions options; options.script_requirement = eawr::campaign::ScriptRequirement::none;
    options.content = [](const campaign::ConflictRecord& record) { return eawr::core::Result<tactical::TacticalContent>::success(content(record)); };
    return options;
}
void roundtrip(campaign::GameSession& game, const eawr::sim::PartitionExecutor& executor,
    const cp::GameLoadOptions& options = load_options()) {
    const auto identities = cp::game_identities(game.galaxy().setup());
    const auto bytes = take(cp::save_game_checkpoint(game, identities));
    auto restored = take(cp::load_game_checkpoint(bytes, identities, options, executor));
    expect(restored.session.state_sha256() == game.state_sha256(), "restore retains role/controller/lead hash");
    expect(take(cp::save_game_checkpoint(restored.session, identities)) == bytes, "checkpoint bytes are canonical after pending/active role restoration");
    expect(restored.session.galaxy().seat_control() == game.galaxy().seat_control(), "pending choice, controller state and leads retained");
    if (game.battle()) expect(*restored.session.conflict() == *game.conflict(), "effective whole-team mapping restored");
    for (int i = 0; i < 3; ++i)
        expect(take(restored.session.step(executor)).state_hash.get() == take(game.step(executor)).state_hash.get(), "restored child continues identically through readiness waits");
}
// A checkpoint of a session whose join window is open (no gate: it closes on the next step, so nothing here steps `game`).
void window_checkpoint(campaign::GameSession& game) {
    const auto identities = cp::game_identities(game.galaxy().setup());
    const auto bytes = take(cp::save_game_checkpoint(game, identities));
    auto restored = take(cp::load_game_checkpoint(bytes, identities, load_options(), eawr::sim::InlineExecutor{}));
    expect(restored.session.state_sha256() == game.state_sha256(), "an open join window restores with the same hash");
    expect(take(cp::save_game_checkpoint(restored.session, identities)) == bytes, "an open join window has canonical checkpoint bytes");
    expect(restored.session.galaxy().seat_control() == game.galaxy().seat_control(), "the open window's rows are retained");
}
void roster_and_dropout() {
    const eawr::sim::InlineExecutor executor;
    const galactic::CommandPayload role = galactic::JoinBattleSide{11, galactic::BattleJoinSide::second};
    auto wire = galactic::encode_payload(role);
    expect(galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side, wire) == role,
        "join choice command has canonical replay bytes");
    wire.push_back(1);
    expect(!galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side, wire),
        "join wire refuses extra bytes");
    wire.pop_back(); wire.back() = 0;
    expect(!galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side, wire),
        "pending is service-owned state and cannot be selected from the wire");
    wire.back() = 3;
    expect(galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side, wire)
            == galactic::CommandPayload{galactic::JoinBattleSide{11, galactic::BattleJoinSide::stay_out}},
        "side 3 is the stay-out choice (Spectate)");
    wire.back() = 4;
    expect(galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side, wire)
            == galactic::CommandPayload{galactic::JoinBattleSide{11, galactic::BattleJoinSide::spectate}},
        "side 4 is the spectate choice");
    for (const auto coop : {false, true}) {
        const auto config = setup(coop);
        expect(static_cast<bool>(galactic::validate_setup(config)), "8-seat coop and 4v4 admit two AI factions");
        galactic::GalacticReplay replay; replay.setup = config;
        const auto bytes = take(galactic::write_replay(replay));
        expect(take(galactic::parse_replay(bytes)) == replay, "seat policy extension round trips without graph extension");
        auto broken = config; broken.seats.insert(broken.seats.begin() + 8, {{13}, 1, galactic::SeatKind::human, 8, false, 1});
        expect(!galactic::validate_setup(broken), "inactive reconnect slots consume the eight-human roster limit");
        // A third side (#8071): its seat-policy team row is required, the side itself is no longer refused.
        broken = config; broken.seats[7].human_side_id = 3;
        expect(refused_with(galactic::validate_setup(broken), "seat policy must list every human side and faction once"),
            "a third human side without its seat-policy team row is refused by the seat-policy rule");
        broken.seat_control->teams.push_back({3, {8}, false});
        expect(refused_with(galactic::validate_setup(broken), "human sides need distinct factions"),
            "a third human side on a faction another side holds is refused");
        broken = config; broken.seat_control->teams.front().lead = {77};
        expect(!galactic::validate_setup(broken), "lead must be active member of its team");
        broken = config; broken.seat_control->controllers.back().kind = galactic::FactionControl::human;
        expect(!galactic::validate_setup(broken), "nonplayer mod faction remains AI");
        broken = config; broken.seat_control->controllers.back().state.resize(16385);
        expect(!galactic::write_replay({broken, 0, {}}), "untrusted persistent controller payload is bounded before allocation/encoding");
        broken = config;
        for (auto& seat : broken.seats) if (seat.player == 1) seat.active = seat.kind == galactic::SeatKind::ai;
        broken.seat_control->teams.front().lead = {};
        broken.seat_control->controllers.front().kind = galactic::FactionControl::ai;
        expect(static_cast<bool>(galactic::validate_setup(broken)), "tick-zero disconnected human team permits its active fallback issuer");
        auto game = take(campaign::GameSession::create(config));
        check(game.submit({{0, {1}, 1}, galactic::SeatLeave{}})); (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->control.teams.front().lead.value == 2, "leaving lead reassigns deterministically");
        expect(game.galaxy().seat_control()->control.controllers.front().kind == galactic::FactionControl::human, "remaining seat retains faction control");
        const auto humans = coop ? 8U : 4U;
        for (std::uint32_t seat = 2; seat <= humans; ++seat) {
            check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::SeatLeave{}})); (void)take(game.step(executor));
        }
        expect(game.galaxy().seat_control()->control.teams.front().lead.value == 0
            && game.galaxy().seat_control()->control.controllers.front().kind == galactic::FactionControl::ai,
            "last human dropout activates configured faction AI with no lead");
        expect(game.galaxy().seats()[8].active, "bound fallback AI issuer is activated");
        check(game.submit({{game.completed_tick(), {1}, 2}, galactic::SeatRejoin{}})); (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->control.teams.front().lead.value == 1
            && game.galaxy().seat_control()->control.controllers.front().kind == galactic::FactionControl::human,
            "reconnect reactivates the human faction and lead");
        expect(!game.galaxy().seats()[8].active, "fallback AI issuer is disabled on reconnect");
        roundtrip(game, executor);
        broken = config; broken.seat_control->controllers.front().dropout = galactic::FactionControl::passive;
        auto passive = take(campaign::GameSession::create(broken));
        for (std::uint32_t seat = 1; seat <= humans; ++seat) check(passive.submit({{0, {seat}, 1}, galactic::SeatLeave{}}));
        (void)take(passive.step(executor));
        expect(passive.galaxy().seat_control()->control.controllers.front().kind == galactic::FactionControl::passive
            && !passive.galaxy().seats()[8].active, "explicit passive dropout policy does not activate AI");
    }
}
void campaign_accounts(campaign::ConflictRecord& record) {
    record.tactical.campaign.emplace();
    for (const auto player : {record.invader, record.defender}) {
        tactical::EconomyPlayer account; account.player = player; account.credit_cap = math::Fixed{};
        record.tactical.campaign->players.push_back(account);
    }
}

// The battle player a join choice puts a seat on in a conflict of player 1 against player 3: the player team is player 1.
// A seat that stays out has no battle player (0).
tactical::PlayerId side_player(const galactic::BattleJoinSide side) {
    return side == galactic::BattleJoinSide::first ? 1U : side == galactic::BattleJoinSide::second ? 3U : 0U;
}
// Owner decision O1 (12-01): what a seat that has not chosen when the countdown ends becomes. One named constant; the tests
// below follow it, and `deadline_default_both_values` runs both values explicitly.
constexpr galactic::BattleJoinSide deadline_default = galactic::battle_join_deadline_default;

// D11-D13 (legacy #8082): every uninvolved human seat joins a side before the battle starts: mixed choices, a join that is
// only partly decided at a save, the AI keeping or losing its side, and the split of the units among the joiners.
void join_choice_and_checkpoint() {
    using Side = galactic::BattleJoinSide;
    const std::array<std::array<Side, 4>, 3> scenarios{{
        {Side::first, Side::second, Side::first, Side::first},      // seat 6 takes over the AI side, the rest join the player team
        {Side::first, Side::first, Side::first, Side::first},       // nobody joins the AI side: it keeps commanding
        {Side::second, Side::second, Side::second, Side::second}}}; // everybody takes the AI side
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::size_t index = 0;
        for (const auto& choices : scenarios) for (const bool controllers : {false, true}) {
            const auto config = setup(false, 4); auto record = conflict(config, 3, true);
            if (controllers) campaign_accounts(record);
            const auto tables = content(record);
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            const auto& opened = *game.galaxy().seat_control()->battle;
            expect(!opened.resolved && opened.joins.size() == 4 && opened.first_player == 1 && opened.second_player == 3
                && opened.deadline_tick - opened.started_tick == 30U * galactic::galactic_frames_per_second
                && std::all_of(opened.joins.begin(), opened.joins.end(), [](const auto& row) {
                    return row.side == Side::stay_out && row.seat.value >= 5 && row.seat.value <= 8; }),
                "#9635: every uninvolved human seat starts on stay_out in a room without the readiness gate too");
            expect(!game.battle_view({5}), "a seat that stays out sees no battle");
            window_checkpoint(game);
            expect(game.battle()->completed_tick() == 0 && game.galaxy().clock().galactic_frame == 1, "the window before the tactical start steps neither galaxy nor child");
            // The window is the tick that starts the tactical child: every command below is applied before the roles resolve.
            check(game.submit({{game.completed_tick(), {1}, 1}, galactic::JoinBattleSide{record.id, Side::first}}));
            check(game.submit({{game.completed_tick(), {5}, 1}, galactic::JoinBattleSide{record.id + 1, choices[0]}}));
            check(game.submit({{game.completed_tick(), {5}, 2}, galactic::JoinBattleSide{record.id, choices[0]}}));
            check(game.submit({{game.completed_tick(), {5}, 3}, galactic::JoinBattleSide{record.id,
                choices[0] == Side::first ? Side::second : Side::first}}));
            for (std::uint32_t seat = 6; seat <= 8; ++seat)
                check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, choices[seat - 5]}}));
            const auto published = take(game.step(executor));
            std::size_t refused = 0, unknown = 0;
            for (const auto& event : game.galaxy().snapshot()->events()) {
                if (event.reason == galactic::GalacticRejectReason::not_authorized) ++refused;
                if (event.reason == galactic::GalacticRejectReason::unknown_subject) ++unknown;
            }
            expect(refused == 2 && unknown == 1, "a fighting seat has nothing to join, a stale conflict id decides nothing, a decided join never changes");
            expect(game.galaxy().seat_control()->battle->joins.front().side == choices[0], "the first choice of a seat stays");
            expect(game.galaxy().seat_control()->battle->resolved && game.battle()->completed_tick() == 1, "the tick resolves the roles and starts the battle");
            for (std::uint32_t seat = 5; seat <= 8; ++seat) {
                const auto mapping = std::find_if(game.conflict()->seats.begin(), game.conflict()->seats.end(), [&](const auto& row) { return row.seat.value == seat; });
                const auto player = side_player(choices[seat - 5]);
                expect(mapping != game.conflict()->seats.end() && mapping->player == player, "a joiner fights for the side it chose");
                const auto view = take(game.battle_view({seat}));
                expect(view.commandable && view.perspective == player, "a joiner's view is the side it chose");
            }
            const bool taken = std::any_of(choices.begin(), choices.end(), [](const Side side) { return side == Side::second; });
            const bool ai_bound = std::any_of(game.conflict()->seats.begin(), game.conflict()->seats.end(), [](const auto& row) { return row.seat.value == 11; });
            expect(ai_bound != taken, "the AI stops commanding a side that players joined and keeps it otherwise");
            expect(game.battle_controller(3) == (taken ? galactic::FactionControl::human : galactic::FactionControl::ai), "an AI side taken over has human control in the battle");
            expect(game.galaxy().seat_control()->control.controllers[2].kind == galactic::FactionControl::ai, "the galactic AI controller is never gifted to the joiners");
            if (controllers) {
                const auto& policy = *game.battle()->controller_policy();
                for (std::uint32_t seat = 5; seat <= 8; ++seat) {
                    const auto bound = std::find_if(policy.seats.begin(), policy.seats.end(), [&](const auto& row) { return row.seat.value == seat; });
                    expect(bound != policy.seats.end() && bound->active && bound->player == side_player(choices[seat - 5]),
                        "the controller policy follows the joins, including seats of other factions");
                }
                std::map<std::uint32_t, int> roots;
                for (const auto& instance : game.battle()->snapshot()->instances()) if (instance.owner == 3) ++roots[instance.controller_seat.value];
                bool inside = !roots.empty(); int most = 0, least = 1 << 20;
                for (const auto& [seat, count] : roots) {
                    inside = inside && (taken ? seat >= 5 && seat <= 8 && choices[seat - 5] == Side::second : seat == 11);
                    most = std::max(most, count); least = std::min(least, count);
                }
                expect(inside, "an AI side's units go to the players who joined it, or stay with its AI seat when nobody did");
                // D12: all of the AI side's units are split among its joiners, by the ordinary round robin.
                if (taken) expect(most - least <= 1 && static_cast<std::size_t>(std::count(choices.begin(), choices.end(), Side::second)) == roots.size(),
                    "every joiner of an AI side commands part of its units");
            }
            expect(take(campaign::seat_battle_view(published, {5})).perspective == side_player(choices[0]),
                "the retained publication can build a joiner's view without the live session");
            check(game.submit({{game.completed_tick(), {5}, 4}, galactic::SeatLeave{}}));
            (void)take(game.step(executor));
            expect(game.galaxy().seat_control()->control.teams[1].lead.value == 6, "a battle dropout reassigns the team lead");
            roundtrip(game, executor);
            check(game.submit({{game.completed_tick(), {5}, 5}, galactic::SeatRejoin{}}));
            (void)take(game.step(executor));
            expect(take(game.battle_view({5})).perspective == side_player(choices[0]), "a reconnected seat resumes the side it joined");
            const auto hash = game.state_sha256();
            if (workers == 1) reference.push_back(hash);
            else expect(hash == reference[index], "join/dropout/checkpoint hashes equal on 1/2/4/8 workers for each scenario");
            ++index;
        }
    }
}
// #8810: a save while the readiness window is open, after one seat joined a side and one fighter reported. The restored copy
// holds the same rows, takes the remaining join and reports, starts the battle on the same tick and stays equal afterwards.
void readiness_window_checkpoint() {
    using Side = galactic::BattleJoinSide;
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = n_sides_setup(4, true, 3); config.networked_transport = true;
        auto record = conflict(config, 2, true); campaign_accounts(record); // players 1 and 2 fight; seats 3 and 4 are uninvolved
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), {3}, 1}, galactic::JoinBattleSide{record.id, Side::first}}));
        check(game.submit({{game.completed_tick(), {1}, 1}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        const auto open = *game.galaxy().seat_control()->battle;
        expect(open.resolved && !open.ready_resolved && open.joins.size() == 2 && open.joins.front().side == Side::first
            && open.joins.back().side == Side::stay_out && open.ready.size() == 3 && open.ready.front().ready && !open.ready.back().ready
            && game.battle()->completed_tick() == 0, "the save happens with one join and one report in, and the battle not started");
        const auto identities = cp::game_identities(game.galaxy().setup());
        const auto bytes = take(cp::save_game_checkpoint(game, identities));
        auto loaded = take(cp::load_game_checkpoint(bytes, identities, load_options(), executor));
        auto& copy = loaded.session;
        expect(copy.state_sha256() == game.state_sha256() && copy.galaxy().seat_control()->battle == open
            && *copy.conflict() == *game.conflict(), "the open window restores with its rows and seat bindings");
        const auto step_both = [&] {
            const auto original = take(game.step(executor)).state_hash.get();
            expect(take(copy.step(executor)).state_hash.get() == original, "the restored copy agrees on every tick");
        };
        for (auto* peer : {&game, &copy}) {
            check(peer->submit({{peer->completed_tick(), {4}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
            for (const std::uint32_t seat : {2U, 3U})
                check(peer->submit({{peer->completed_tick(), {seat}, 2}, galactic::BattleViewReady{record.id}}));
        }
        step_both();
        expect(!copy.galaxy().seat_control()->battle->ready_resolved && copy.battle()->completed_tick() == 0,
            "the seat that joined after the load still has to report");
        for (auto* peer : {&game, &copy}) check(peer->submit({{peer->completed_tick(), {4}, 2}, galactic::BattleViewReady{record.id}}));
        for (int tick = 0; tick < 8; ++tick) step_both();
        for (auto* peer : {&game, &copy}) {
            expect(peer->galaxy().seat_control()->battle->ready_resolved && peer->battle()->completed_tick() > 1, "the last report starts the battle");
            for (const auto& [seat, player] : {std::pair{1U, 1U}, {2U, 2U}, {3U, 1U}, {4U, 2U}})
                expect(take(peer->battle_view({seat})).perspective == player, "every seat fights for its side after the load");
        }
        const auto hash = copy.state_sha256();
        if (workers == 1) reference = hash; else expect(hash == reference, "the continued battle has the same bytes on 1/2/4/8 workers");
    }
}
// #8810: battle role rows no session writes are refused at the restore; every row state a session does write is accepted.
void malformed_battle_roles_restore() {
    using Side = galactic::BattleJoinSide;
    namespace archive = galactic::checkpoint_detail;
    const auto config = setup();
    const auto restored = [&](const bool gate, const auto& mutate) -> std::string {
        auto world = take(galactic::GalacticSession::create(config));
        check(world.begin_battle_roles(42, 1, 3, 0, 100, gate ? std::optional<std::uint64_t>{1000} : std::nullopt));
        auto state = world.seat_control();
        archive::Writer original; original(state);
        mutate(*state->battle);
        archive::Writer replacement; replacement(state);
        auto bytes = take(world.save_checkpoint_state());
        const auto at = std::search(bytes.begin(), bytes.end(), original.bytes.begin(), original.bytes.end());
        if (at == bytes.end()) return "seat control not found in the checkpoint owner";
        const auto offset = at - bytes.begin();
        bytes.erase(at, at + static_cast<std::ptrdiff_t>(original.bytes.size()));
        bytes.insert(bytes.begin() + offset, replacement.bytes.begin(), replacement.bytes.end());
        auto fresh = take(galactic::GalacticSession::create(config));
        const auto result = fresh.load_checkpoint_state(bytes);
        return result ? std::string{} : result.error().message;
    };
    using Roles = galactic::BattleRoleChoice;
    for (const bool gate : {false, true}) {
        const auto untouched = restored(gate, [](Roles&) {});
        expect(untouched.empty(), "the rows a session writes restore: " + untouched);
    }
    for (const auto side : {Side::first, Side::second, Side::stay_out, Side::spectate})
        expect(restored(true, [&](Roles& roles) { roles.joins.front().side = side; }).empty(), "every choice restores");
    const auto refused = [&](const std::string& phrase, const std::string& label, const auto& mutate) {
        const auto message = restored(true, mutate);
        expect(message.find(phrase) != std::string::npos, label + " is refused: " + message);
    };
    refused("invalid conflict or side", "a battle without a conflict", [](Roles& roles) { roles.conflict = 0; });
    refused("invalid conflict or side", "one player on both sides", [](Roles& roles) { roles.second_player = roles.first_player; });
    refused("invalid conflict or side", "an unlisted player", [](Roles& roles) { roles.second_player = 99; });
    refused("end before they started", "a join deadline before the start", [](Roles& roles) { roles.started_tick = 101; });
    refused("end before they started", "a readiness deadline before the start", [](Roles& roles) {
        roles.started_tick = 50; roles.ready_deadline_tick = 49; });
    refused("rows are unordered", "a second row of one seat", [](Roles& roles) { roles.joins.push_back(roles.joins.back()); });
    refused("rows are unordered", "swapped readiness rows", [](Roles& roles) { std::swap(roles.ready.front(), roles.ready.back()); });
    refused("join row is invalid", "an unknown seat's join", [](Roles& roles) { roles.joins.back().seat = {99}; });
    refused("join row is invalid", "an unknown side", [](Roles& roles) { roles.joins.back().side = static_cast<Side>(5); });
    refused("readiness row is invalid", "a readiness row nobody can answer", [](Roles& roles) { roles.ready.back().seat = {99}; });
}
// #10375: two seats outside the battle watch it. The choice is session state: it survives a save, a seat that drops and
// rejoins watches again, and the battle's end drops the rows.
void watching_seats_keep_their_choice_over_a_rejoin() {
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = setup(false, 4); const auto record = conflict(config, 3, true);
        auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        for (std::uint32_t seat = 5; seat <= 6; ++seat)
            check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, galactic::BattleJoinSide::spectate}}));
        (void)take(game.step(executor));
        const auto side = [&](const std::uint32_t seat) {
            const auto& joins = game.galaxy().seat_control()->battle->joins;
            const auto row = std::find_if(joins.begin(), joins.end(), [seat](const auto& value) { return value.seat.value == seat; });
            return row == joins.end() ? galactic::BattleJoinSide::pending : row->side;
        };
        expect(side(5) == galactic::BattleJoinSide::spectate && side(6) == galactic::BattleJoinSide::spectate, "two seats watch at once");
        check(game.submit({{game.completed_tick(), {5}, 2}, galactic::SeatLeave{}}));
        (void)take(game.step(executor));
        roundtrip(game, executor);
        check(game.submit({{game.completed_tick(), {5}, 3}, galactic::SeatRejoin{}}));
        (void)take(game.step(executor));
        expect(side(5) == galactic::BattleJoinSide::spectate && side(6) == galactic::BattleJoinSide::spectate,
            "a rejoined seat still watches, and the other one keeps watching");
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash;
        else expect(hash == reference, "watch and rejoin hashes equal on 1/2/4/8 workers");
    }
}
// D11 / #9635: a seat that does nothing stays out from the first tick and holds nothing: the battle starts on the tick after it
// opened, with the seat bound to no battle player, the same tick everywhere (two human fighters: the lower human side is the
// player team); a save while the window is open keeps the row.
void uninvolved_seat_stays_out_at_once() {
    const eawr::sim::InlineExecutor executor;
    const auto config = n_sides_setup(3, true);
    const auto record = conflict(config, 2); // player 1 against player 2; seat 3 (player 3) is not in it
    auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
    (void)take(game.step(executor));
    const auto opened = *game.galaxy().seat_control()->battle;
    expect(opened.first_player == 1 && opened.second_player == 2 && opened.joins.size() == 1 && opened.joins.front().seat.value == 3
        && opened.joins.front().side == galactic::BattleJoinSide::stay_out && !opened.resolved,
        "two human fighting sides: the lower human side is the player team; the third seat stays out");
    window_checkpoint(game);
    (void)take(game.step(executor));
    expect(game.galaxy().seat_control()->battle->resolved && game.completed_tick() < opened.deadline_tick && game.battle()->completed_tick() == 1,
        "nothing waits for the seat or for the join countdown");
    expect(game.galaxy().seat_control()->battle->joins.front().side == galactic::BattleJoinSide::stay_out, "no choice keeps the seat out");
    const auto mapping = std::find_if(game.conflict()->seats.begin(), game.conflict()->seats.end(), [](const auto& row) { return row.seat.value == 3; });
    expect(mapping != game.conflict()->seats.end() && mapping->player == 0, "the seat is bound to no battle player (it stays on the galaxy)");
    roundtrip(game, executor);
}
// A room without the readiness gate has no gate to hold: its window is the tick that starts the tactical child, whichever
// deadline the caller names, and resolving the roles changes no row (a legacy `pending` row of an old save is the only one the
// deadline default decides).
void no_gate_window_closes_at_the_tactical_start() {
    using Side = galactic::BattleJoinSide;
    expect(deadline_default == Side::stay_out, "owner O1: a legacy seat that has not chosen stays out");
    const auto config = setup(false, 4); const auto record = conflict(config, 3, true);
    for (const Side side : {Side::first, Side::second, Side::stay_out, Side::pending}) {
        auto world = take(galactic::GalacticSession::create(config));
        check(world.begin_battle_roles(record.id, record.invader, record.defender, 0, 100));
        expect(!world.seat_control()->battle->resolved && !world.battle_ready_pending(), "no gate: the roles resolve at the tactical start");
        expect(world.resolve_battle_roles(1, side), "no open row: the start resolves the roles at once");
        const auto& battle = *world.seat_control()->battle;
        expect(battle.resolved && !battle.joins.empty() && std::all_of(battle.joins.begin(), battle.joins.end(),
            [&](const auto& join) { return join.side == Side::stay_out; }), "every uninvolved seat stays out whatever default the caller names");
    }
}
// Step 1 of the bystander work: a seat that stays on the galaxy is a join decision like a side. Accepted once from an
// uninvolved human seat while the join is open, refused from a participant, a stale conflict and after the join is
// resolved; it binds the seat to no battle player (no view, no controller, no units) and survives a checkpoint; the bytes
// are equal on 1/2/4/8 workers.
void stay_out_choice() {
    using Side = galactic::BattleJoinSide;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::size_t index = 0;
        for (const bool controllers : {false, true}) {
            const auto config = setup(false, 4); auto record = conflict(config, 3, true);
            if (controllers) campaign_accounts(record);
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            expect(game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out && !game.galaxy().seat_control()->battle->resolved,
                "the seat stays out from the start");
            window_checkpoint(game);
            // The window is the tick that starts the tactical child: the commands below are applied before the roles resolve.
            check(game.submit({{game.completed_tick(), {1}, 1}, galactic::JoinBattleSide{record.id, Side::stay_out}}));
            check(game.submit({{game.completed_tick(), {5}, 1}, galactic::JoinBattleSide{record.id + 1, Side::spectate}}));
            check(game.submit({{game.completed_tick(), {5}, 2}, galactic::JoinBattleSide{record.id, Side::spectate}}));
            check(game.submit({{game.completed_tick(), {5}, 3}, galactic::JoinBattleSide{record.id, Side::stay_out}}));
            for (std::uint32_t seat = 6; seat <= 8; ++seat)
                check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, seat == 7 ? Side::second : Side::first}}));
            (void)take(game.step(executor));
            std::size_t refused = 0, unknown = 0;
            for (const auto& event : game.galaxy().snapshot()->events()) {
                if (event.reason == galactic::GalacticRejectReason::not_authorized) ++refused;
                if (event.reason == galactic::GalacticRejectReason::unknown_subject) ++unknown;
            }
            expect(refused == 1 && unknown == 1, "a seat of a fighting faction cannot stay out of its own battle; a stale conflict id decides nothing");
            expect(game.galaxy().seat_control()->battle->joins.front() == galactic::BattleJoin{{5}, Side::stay_out}
                && game.galaxy().seat_control()->battle->resolved && game.battle()->completed_tick() == 1,
                "the seat switched twice and ended on stay out; it does not hold the battle");
            const auto mapping = std::find_if(game.conflict()->seats.begin(), game.conflict()->seats.end(), [](const auto& row) { return row.seat.value == 5; });
            expect(mapping != game.conflict()->seats.end() && mapping->player == 0, "a seat that stays out is bound to no battle player");
            expect(!game.battle_view({5}), "a seat that stays out has no battle view");
            expect(take(game.battle_view({6})).perspective == 1 && take(game.battle_view({7})).perspective == 3, "the seats that joined a side fight for it");
            for (const auto& instance : game.battle()->snapshot()->instances())
                expect(instance.controller_seat.value != 5, "no unit is commanded by the seat that stays out");
            if (controllers) {
                const auto& policy = *game.battle()->controller_policy();
                const auto bound = std::find_if(policy.seats.begin(), policy.seats.end(), [](const auto& row) { return row.seat.value == 5; });
                expect(bound == policy.seats.end() || !bound->active, "a seat that stays out is not a controller of the battle");
            }
            check(game.submit({{game.completed_tick(), {5}, 4}, galactic::JoinBattleSide{record.id, Side::first}}));
            (void)take(game.step(executor));
            expect(game.galaxy().snapshot()->events().front().reason == galactic::GalacticRejectReason::not_authorized
                && game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out,
                "a fighting join after the join is resolved is refused");
            for (const auto side : {Side::spectate, Side::stay_out}) {   // #9966: the stay_out / spectate switch stays open while the battle runs
                check(game.submit({{game.completed_tick(), {5}, 5 + static_cast<std::uint32_t>(side)}, galactic::JoinBattleSide{record.id, side}}));
                (void)take(game.step(executor));
                expect(game.galaxy().seat_control()->battle->joins.front().side == side, "the switch stays open after the join is resolved");
            }
            roundtrip(game, executor);
            expect(!game.battle_view({5}) && game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out,
                "a checkpoint mid-battle restores the stay-out seat with no battle player");
            const auto hash = game.state_sha256();
            if (workers == 1) reference.push_back(hash);
            else expect(hash == reference[index], "stay-out: the same bytes on 1/2/4/8 workers");
            ++index;
        }
    }
}
void stay_out_clock_admission() {
    using Side = galactic::BattleJoinSide;
    const eawr::sim::InlineExecutor executor;
    auto config = setup(false, 4); config.networked_transport = true;
    auto record = conflict(config, 3, true);
    auto game = take(campaign::GameSession::create(config));
    check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
    (void)take(game.step(executor));
    check(game.submit({{game.completed_tick(), {5}, 1}, galactic::JoinBattleSide{record.id, Side::stay_out}}));
    for (std::uint32_t seat = 6; seat <= 8; ++seat)
        check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, Side::first}}));
    (void)take(game.step(executor));
    expect(game.conflict() && game.galaxy().seat_control()->battle->resolved, "the stay-out battle starts");
    const auto pause = game.child_paused();
    const auto speed = game.galaxy().clock().tactical_speed;
    check(game.submit({{game.completed_tick(), {5}, 2}, galactic::PauseGalaxy{}}));
    check(game.submit({{game.completed_tick(), {5}, 3}, galactic::ResumeGalaxy{}}));
    check(game.submit({{game.completed_tick(), {5}, 4}, galactic::SetSpeed{true, math::Fixed::from_integer(2).value()}}));
    const auto refused = take(game.step(executor));
    expect(refused.diagnostics.size() >= 3, "the shared pause, resume and tactical speed commands are refused");
    expect(game.child_paused() == pause, "the spectator does not change the child pause");
    expect(game.galaxy().clock().tactical_speed == speed, "the spectator does not change tactical speed");
    const auto faster = math::Fixed::from_integer(2).value();
    check(game.submit({{game.completed_tick(), {1}, 1}, galactic::SetSpeed{true, faster}}));
    (void)take(game.step(executor));
    expect(game.galaxy().clock().tactical_speed == faster, "a fighting seat can still change tactical speed");
}
// #9283: the money of a faction that has a ledger in the battle is the battle's until it returns. A held order of such a faction is
// refused whatever it is; an uninvolved faction spends its own balance and the return leaves that balance as the order left it.
void stay_out_treasury_belongs_to_the_battle() {
    const auto config = setup(false, 4);
    campaign::ConflictRecord record = conflict(config, 3, true);
    record.tactical.campaign.emplace();
    for (const std::uint32_t player : {1U, 3U}) {
        tactical::EconomyPlayer account; account.player = player; account.credits = math::Fixed::from_integer(100).value();
        record.tactical.campaign->players.push_back(account);
    }
    const auto galaxy = take(galactic::GalacticSession::create(config));
    const auto snapshot = galaxy.snapshot();
    const galactic::CommandPayload order = galactic::SetFleetOrbitSlot{snapshot->fleets().front().id, 2};
    const auto ledger_faction = campaign::stayout_order_verdict(order, record, *snapshot, 1);
    expect(ledger_faction.kind_allowed && ledger_faction.refusal == std::string(campaign::stayout_treasury_reason),
        "a faction with a ledger in the battle gives no galaxy order while it runs: two owners of one treasury never exist");
    const auto other = campaign::stayout_order_verdict(order, record, *snapshot, 2);
    expect(other.kind_allowed && (!other.refusal || *other.refusal != std::string(campaign::stayout_treasury_reason)),
        "an uninvolved faction is not held by the treasury rule");
    expect(!campaign::stayout_treasury_locked(record, 2) && campaign::stayout_treasury_locked(record, 3) && !campaign::stayout_treasury_locked(record, 0),
        "only the players with a battle ledger are locked");
}
// #9283: a seat that stays out of the battle gives independent paused-galaxy orders while the child runs. The order commits at
// once on every peer; the galaxy clock stays frozen; the new fleet's identity comes from the block the child never reaches;
// orders that touch the battle are refused with a visible reason; a seat inside the battle cannot use the galaxy; a checkpoint
// mid-battle restores the ordered state; the bytes are equal on 1/2/4/8 workers.
void stay_out_orders_during_battle() {
    using Side = galactic::BattleJoinSide;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = setup(false, 4); config.networked_transport = true;
        config.rules.maximum_fleet_movement_distance = math::Fixed::from_integer(5000).value();
        config.fleet_control.emplace(); // the room's paused-galaxy policy (#8956): the same orders a paused galaxy admits
        for (const auto& fleet : config.fleets) for (const auto& member : fleet.members)
            if (std::none_of(config.fleet_control->types.begin(), config.fleet_control->types.end(), [&](const auto& row) { return row.type == member.type; }))
                config.fleet_control->types.push_back({member.type, false, true, false});
        std::sort(config.fleet_control->types.begin(), config.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
        config.fleet_control->pause = galactic::PausePolicy::admit_all();
        auto record = conflict(config, 3, true);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        std::vector<std::string> parent_hashes{take(game.step(executor)).state_hash.get()};
        check(game.submit({{game.completed_tick(), {5}, 1}, galactic::JoinBattleSide{record.id, Side::stay_out}}));
        for (std::uint32_t seat = 6; seat <= 8; ++seat)
            check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, Side::first}}));
        parent_hashes.push_back(take(game.step(executor)).state_hash.get());
        expect(game.conflict() && game.galaxy().seat_control()->battle->resolved, "the stay-out battle starts");
        const auto next_id = game.galaxy().next_entity_id();
        const auto child_first = *game.conflict()->tactical.first_free_entity_id;
        expect(child_first >= next_id + galactic::galactic_stayout_entity_block, "the child allocates above the block the galaxy keeps");
        const auto frozen = game.galaxy().completed_tick();
        const auto snapshot = game.galaxy().snapshot();
        const auto own = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& fleet) { return fleet.owner == 2; });
        expect(own != snapshot->fleets().end() && own->members.size() >= 2, "the staying seat's faction has a fleet to order");
        const auto fleets_before = snapshot->fleets().size();
        const auto own_id = own->id; const auto first_member = own->members[0].id; const auto second_member = own->members[1].id;
        const auto has_reason = [](const auto& tick, const std::string_view text) {
            return std::any_of(tick.diagnostics.begin(), tick.diagnostics.end(), [&](const auto& row) { return row.message.find(text) != std::string::npos; });
        };
        // Allowed: split two members into a new fleet (allocates an identity).
        check(game.submit({{game.completed_tick(), {5}, 2}, galactic::TransferFleetMembers{{{own_id, first_member}, {own_id, second_member}}, 0, 1}}));
        auto applied = take(game.step(executor));
        parent_hashes.push_back(applied.state_hash.get());
        expect(!has_reason(applied, "unavailable") && !has_reason(applied, "battle is in progress"), "a stay-out order is admitted during the battle");
        const auto after = game.galaxy().snapshot();
        std::string why;
        for (const auto& event : after->events())
            if (event.kind == galactic::GalacticEventKind::command_rejected) why += " reject " + std::to_string(static_cast<int>(event.reason));
        expect(after->fleets().size() == fleets_before + 1, "the order took effect at once" + why);
        expect(game.galaxy().completed_tick() == frozen, "the galaxy clock did not advance");
        expect(game.galaxy().next_entity_id() >= next_id && game.galaxy().next_entity_id() < child_first, "the new identity lies below the child's range");
        // Refused: the battle's own fleet.
        const auto contested = record.forces.front().parent;
        const auto fleets_now = after->fleets().size();
        check(game.submit({{game.completed_tick(), {5}, 3}, galactic::SetFleetOrbitSlot{contested, 2}}));
        auto locked = take(game.step(executor));
        parent_hashes.push_back(locked.state_hash.get());
        expect(has_reason(locked, "a battle is in progress"), "an order on a fleet in the battle is refused with a visible reason");
        expect(game.galaxy().snapshot()->fleets().size() == fleets_now, "a refused order changes nothing");
        // Refused: a seat inside the battle has no galaxy.
        check(game.submit({{game.completed_tick(), {6}, 2}, galactic::SetFleetOrbitSlot{own_id, 2}}));
        auto inside = take(game.step(executor));
        parent_hashes.push_back(inside.state_hash.get());
        expect(has_reason(inside, "unavailable while a child is active"), "a seat inside the battle cannot give galaxy orders");
        // Replay: the recorded session reproduces every parent step, orders during the battle included.
        auto replayed = take(campaign::GameSession::from_recording(game.recording(), [&](const auto&) {
            return eawr::core::Result<tactical::TacticalContent>::success(content(record));
        }, {}, eawr::campaign::ScriptRequirement::none));
        for (const auto& hash : parent_hashes)
            expect(take(replayed.step(executor)).state_hash.get() == hash, "stay-out orders reproduce from the parent recording");
        roundtrip(game, executor);
        const auto hash = game.state_sha256();
        if (workers == 1) reference.push_back(hash);
        else expect(hash == reference.front(), "stay-out orders: the same bytes on 1/2/4/8 workers");
    }
}
// #10375: a co-op pair (seats 5 and 6, both player 2) stays out while players 1 and 3 fight. Both give the orders a paused
// galaxy takes and spend the one shared balance. The same orders in the same order on a galaxy paused by a player with no
// battle (the single-player pause) give the same fleets, queues and credits, and the battle's return keeps them.
void stay_out_coop_partners_share_orders() {
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    auto config = setup(false, 4); config.networked_transport = true;
    config.rules.maximum_fleet_movement_distance = fixed(5000);
    config.rules.fiscal_cycle_frames = 100000; // no income between the orders and the assertions
    config.fleet_control.emplace();
    config.movement.emplace(); config.movement->mode_modifier = fixed(1);
    for (const auto& fleet : config.fleets) for (const auto& member : fleet.members)
        if (std::none_of(config.fleet_control->types.begin(), config.fleet_control->types.end(), [&](const auto& row) { return row.type == member.type; })) {
            config.fleet_control->types.push_back({member.type, false, true, false});
            config.movement->types.push_back({member.type, fixed(2), fixed(100), 0, true, false, false, false});
        }
    std::sort(config.fleet_control->types.begin(), config.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(config.movement->types.begin(), config.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    config.fleet_control->pause = galactic::PausePolicy::admit_all();
    config.player_economy.emplace(); config.fiscal = galactic::FiscalSetup{fixed(2500), {}, {}};
    config.production = galactic::ProductionSetup{5, {}, {}};
    for (const auto& player : config.players) {
        config.movement->players.push_back({player.player_id, fixed(1), fixed(3), false});
        for (const auto& planet : config.planets) config.movement->access.push_back({player.player_id, planet.id, true, false});
        config.player_economy->players.push_back({player.player_id, fixed(1000), fixed(10000), 2, 5});
        config.fiscal->players.push_back({player.player_id, true, fixed(1)});
        const bool human = player.player_id <= 2;
        config.production->players.push_back({player.player_id, human, !human, human, fixed(50), fixed(0), {}, {}, {}, {}});
    }
    for (const auto& planet : config.planets) {
        config.movement->planets.push_back({planet.id, fixed(1), false});
        config.fiscal->planets.push_back({planet.id, fixed(10)});
        galactic::PlanetProduction production;
        production.planet = planet.id; production.target_owner = planet.owner; production.starbase_owner = planet.owner;
        production.ground_occupier = planet.owner; production.space_level = 1; production.maximum_space_level = 5;
        production.ground_slots = 3; production.space_slots = 3; production.maximum_ground_forces = 10;
        production.enabled = true; production.surface_accessible = true;
        galactic::ProductionOffer offer; offer.type = 1000; offer.price = offer.authored_price = fixed(100);
        offer.seconds = fixed(1000); offer.tech = 2; offer.population = fixed(1);
        offer.affiliated = true; offer.direct_build_allowed = true;
        production.offers.push_back(offer);
        offer.type = 1001; offer.kind = galactic::ProductionKind::structure; offer.population = fixed(0);
        production.offers.push_back(offer);
        config.production->planets.push_back(production);
    }
    const auto first_planet = config.planets[1].id, second_planet = config.planets[5].id; // player 2's
    const auto enemy_planet = config.planets[2].id;

    const auto credits = [](const galactic::GalacticSnapshot& snapshot) { return snapshot.player_economy()->players[1].credits; };
    // What the pair can change, without the identities a battle's reservation may move.
    const auto holdings = [&](const galactic::GalacticSnapshot& snapshot) {
        std::vector<std::string> rows{"credits " + std::to_string(credits(snapshot).raw())};
        for (const auto& fleet : snapshot.fleets()) {
            if (fleet.owner != 2) continue;
            auto row = "fleet at " + std::to_string(fleet.orbit) + " slot " + std::to_string(fleet.orbit_slot)
                + (fleet.motion.transit ? " ordered" : " still");
            for (const auto& member : fleet.members) row += " " + std::to_string(member.id);
            rows.push_back(std::move(row));
        }
        for (const auto& planet : snapshot.production()->planets)
            for (std::size_t domain = 0; domain < planet.queues.size(); ++domain)
                for (const auto& entry : planet.queues[domain])
                    rows.push_back("queue " + std::to_string(planet.planet) + "/" + std::to_string(domain) + " type "
                        + std::to_string(entry.type) + " builder " + std::to_string(entry.builder));
        std::sort(rows.begin() + 1, rows.end());
        return rows;
    };
    // The orders of the two partners, one per step; each reads the galaxy as it is by then.
    using Order = std::pair<std::uint32_t, galactic::CommandPayload>;
    const auto own_fleet = [](const galactic::GalacticSnapshot& snapshot, const std::size_t index) {
        std::vector<const galactic::Fleet*> own;
        for (const auto& fleet : snapshot.fleets()) if (fleet.owner == 2) own.push_back(&fleet);
        return own.at(index);
    };
    const auto order = [&](const std::size_t step, const galactic::GalacticSnapshot& snapshot) -> Order {
        using Action = galactic::ProductionAction; using Domain = galactic::ProductionDomain;
        const auto* fleet = own_fleet(snapshot, 0);
        switch (step) {
        case 0: return {5, galactic::ProductionCommand{first_planet, 1000, Action::buy, Domain::ground, 0}};
        case 1: return {6, galactic::ProductionCommand{second_planet, 1001, Action::buy, Domain::ground, 0}};
        case 2: return {6, galactic::ProductionCommand{second_planet, 1000, Action::buy, Domain::ground, 0}};
        case 3: return {5, galactic::ProductionCommand{second_planet, 1000, Action::cancel_index, Domain::ground, 1}}; // the partner's
        case 4: return {5, galactic::TransferFleetMembers{{{fleet->id, fleet->members[0].id}, {fleet->id, fleet->members[1].id}}, 0, 1}};
        case 5: return {6, galactic::MergeFleets{own_fleet(snapshot, 1)->id, fleet->id}};
        case 6: return {6, galactic::SetFleetOrbitSlot{fleet->id, 2}};
        default: return {5, galactic::MoveFleet{fleet->id, {first_planet, enemy_planet}, {}}};
        }
    };
    constexpr std::size_t order_count = 8;

    std::vector<std::vector<std::string>> paused_rows;
    {
        const eawr::sim::InlineExecutor executor;
        auto game = take(campaign::GameSession::create(config));
        (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), {5}, 1}, galactic::PauseGalaxy{}}));
        (void)take(game.step(executor));
        expect(game.galaxy().clock().pause_depth == 1, "the reference galaxy is paused by a player");
        for (std::size_t step = 0; step < order_count; ++step) {
            const auto [seat, payload] = order(step, *game.galaxy().snapshot());
            check(game.submit({{game.completed_tick(), {seat}, 10 + step}, payload}));
            const auto applied = take(game.step(executor));
            expect(applied.diagnostics.empty(), "paused galaxy takes order " + std::to_string(step));
            paused_rows.push_back(holdings(*game.galaxy().snapshot()));
        }
    }

    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto record = conflict(config); campaign_accounts(record); // players 1 and 3 take their treasuries into the battle
        auto tables = content(record);
        tables.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
        tables.victory.contenders = {1, 3}; tables.victory.controlled_players = {1, 3}; tables.victory.humans = {1};
        tables.victory.countdown_frames = 2;
        for (const auto& type : tables.durability.profiles) tables.victory.relevant_types.push_back(type.type_id);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        for (std::uint32_t seat = 1; seat <= 4; ++seat)
            check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::BattleViewReady{record.id}}));
        for (int i = 0; i < 4 && game.battle()->completed_tick() == 0; ++i) (void)take(game.step(executor));
        expect(game.battle()->completed_tick() > 0, "the battle of the other two factions runs");
        const auto& joins = game.galaxy().seat_control()->battle->joins;
        expect(joins.size() == 4 && std::all_of(joins.begin(), joins.end(),
            [](const auto& row) { return row.side == galactic::BattleJoinSide::stay_out; }), "both partners stay out without pressing anything");
        // Every order kind a paused galaxy takes is open to this faction; only the clock stays the battle's.
        const std::vector<galactic::CommandPayload> kinds{galactic::CreateFleet{}, galactic::AddFleetMembers{}, galactic::RemoveFleetMembers{},
            galactic::MergeFleets{}, galactic::SetFleetOrbitSlot{}, galactic::SetFleetPathfinder{}, galactic::TransferFleetMembers{},
            galactic::ProductionCommand{}, galactic::SellObject{}, galactic::MoveFleet{}, galactic::LandFleet{}, galactic::LandUnits{},
            galactic::SetGroundLayout{}, galactic::LaunchFromSurface{}, galactic::LaunchFleet{}, galactic::TransferSurface{},
            galactic::PrepareBlackMarket{}, galactic::BuyBlackMarket{}, galactic::PrepareGalacticAbility{},
            galactic::ExecutePreparedAbility{}, galactic::CancelGalacticAbility{}, galactic::DeployGroundAbility{}};
        for (std::size_t kind = 0; kind < kinds.size(); ++kind) {
            const auto verdict = campaign::stayout_order_verdict(kinds[kind], *game.conflict(), *game.galaxy().snapshot(), 2);
            expect(verdict.kind_allowed && !verdict.refusal, "a bystander faction may give order kind " + std::to_string(kind));
        }
        for (std::size_t step = 0; step < order_count; ++step) {
            const auto [seat, payload] = order(step, *game.galaxy().snapshot());
            check(game.submit({{game.completed_tick(), {seat}, 10 + step}, payload}));
            const auto applied = take(game.step(executor));
            expect(applied.diagnostics.empty(), "stay-out partner gives order " + std::to_string(step)
                + (applied.diagnostics.empty() ? std::string() : ": " + applied.diagnostics.front().message));
            expect(holdings(*game.galaxy().snapshot()) == paused_rows[step], "order " + std::to_string(step) + " does what it does under a pause");
        }
        expect(credits(*game.galaxy().snapshot()) == fixed(800), "three purchases and one cancel on the shared balance");
        const auto after = holdings(*game.galaxy().snapshot());
        expect(std::any_of(after.begin(), after.end(), [](const auto& row) { return row.find(" ordered ") != std::string::npos; }),
            "the fleet move is set while the clock stands");
        // The contested planet stays closed.
        check(game.submit({{game.completed_tick(), {6}, 40}, galactic::MoveFleet{own_fleet(*game.galaxy().snapshot(), 0)->id,
            {first_planet, config.planets[0].id}, {}}}));
        const auto locked = take(game.step(executor));
        expect(std::any_of(locked.diagnostics.begin(), locked.diagnostics.end(), [](const auto& row) {
            return row.message.find(campaign::stayout_battle_reason) != std::string::npos; }) && holdings(*game.galaxy().snapshot()) == after,
            "a move to the contested planet is refused and changes nothing");
        const auto defender = record.tactical.units.back().entity_id;
        // Player 3 has no human: its AI seat (11) ends the battle by losing its ship.
        check(game.submit({{game.completed_tick(), {11}, 1}, input(record, {{0, 3, 1}, {defender}, tactical::DamagePayload{fixed(1000)}})}));
        bool returned{};
        for (int i = 0; i < 20 && !returned; ++i) returned = bool(take(game.step(executor)).result);
        expect(returned && !game.conflict(), "the battle returns");
        expect(holdings(*game.galaxy().snapshot()) == after, "the return keeps the shared credits, queues and fleets as the orders left them");
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash;
        else expect(hash == reference, "co-op stay-out orders: the same bytes on 1/2/4/8 workers");
    }
}
// #8182 note: players of other factions count when the co-op split is enabled. Neither fighting faction has two humans
// here, so the split exists only because seats 2 and 3 will join the AI side, which they then command alone.
void joiners_enable_the_split() {
    const eawr::sim::InlineExecutor executor;
    const auto config = n_sides_setup(3, true, 3);
    auto record = conflict(config, 4, true); // player 1 (one human seat) against the AI faction 4
    campaign_accounts(record);
    auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
    (void)take(game.step(executor));
    expect(game.battle()->controller_policy().has_value(), "joiners of other factions enable the controller policy");
    for (const std::uint32_t seat : {2U, 3U}) check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, galactic::BattleJoinSide::second}}));
    (void)take(game.step(executor));
    expect(game.battle()->completed_tick() == 1, "both joined, so the battle started");
    std::map<std::uint32_t, int> roots;
    for (const auto& instance : game.battle()->snapshot()->instances()) if (instance.owner == 4) ++roots[instance.controller_seat.value];
    expect(roots.size() == 2 && roots.count(2) == 1 && roots.count(3) == 1, "the AI faction's units are split between the two joiners");
    expect(!std::any_of(game.conflict()->seats.begin(), game.conflict()->seats.end(), [](const auto& row) { return row.seat.value == 4; }),
        "the AI seat of a taken side no longer commands");
    roundtrip(game, executor);
}
// Review nit 1 (#8337): exactly one human fights and exactly one joins the AI side. No faction then holds two humans, so
// the controller policy is valid only because two humans on two factions are enough (the validate_controllers relaxation).
void single_joiner_takes_the_ai_side() {
    using Side = galactic::BattleJoinSide;
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = n_sides_setup(2, true, 3);
        auto record = conflict(config, 3, true); // player 1 (seat 1) against the AI faction 3; seat 2 is uninvolved
        campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        expect(game.battle()->controller_policy().has_value(), "one human fighter and one joiner enable the controller policy");
        const auto& opened = *game.galaxy().seat_control()->battle;
        expect(opened.joins.size() == 1 && opened.joins.front() == galactic::BattleJoin{{2}, Side::stay_out}, "the one uninvolved human stays out until it joins");
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
        (void)take(game.step(executor));
        expect(game.battle()->completed_tick() == 1, "the only joiner decided, so the battle started");
        const auto& policy = *game.battle()->controller_policy();
        const auto fighter = std::find_if(policy.seats.begin(), policy.seats.end(), [](const auto& row) { return row.seat.value == 1; });
        const auto joiner = std::find_if(policy.seats.begin(), policy.seats.end(), [](const auto& row) { return row.seat.value == 2; });
        expect(fighter != policy.seats.end() && fighter->active && fighter->player == 1
            && joiner != policy.seats.end() && joiner->active && joiner->player == 3,
            "the policy holds one human on each of the two fighting factions");
        std::map<std::uint32_t, int> own, taken;
        for (const auto& instance : game.battle()->snapshot()->instances()) {
            if (instance.owner == 1) ++own[instance.controller_seat.value];
            if (instance.owner == 3) ++taken[instance.controller_seat.value];
        }
        expect(own.size() == 1 && own.count(1) == 1, "the fighter commands all of its own units");
        expect(taken.size() == 1 && taken.count(2) == 1, "the joiner commands the whole AI side, which no longer has its own seat commanding");
        roundtrip(game, executor);
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash;
        else expect(hash == reference, "one fighter and one joiner: the same bytes on 1/2/4/8 workers");
    }
}
// Review nit 2 (#8337): a seat leaves and returns while the countdown runs, with the controller policy on; a seat that left
// and never returned has nothing to decide, takes the default side, and finds that side again when it returns.
void join_leave_and_return_with_policy() {
    using Side = galactic::BattleJoinSide;
    std::array<std::string, 2> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = n_sides_setup(4, true, 3);
        auto record = conflict(config, 2, true); // players 1 and 2 fight; seats 3 and 4 are uninvolved
        campaign_accounts(record);
        {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            expect(game.battle()->controller_policy().has_value() && game.galaxy().seat_control()->battle->joins.size() == 2,
                "two humans on two factions and two uninvolved seats: the policy is on while the window is open");
            // One window: the seat leaves, returns, and then joins; the other seat joins the other side.
            check(game.submit({{game.completed_tick(), {3}, 1}, galactic::SeatLeave{}}));
            check(game.submit({{game.completed_tick(), {3}, 2}, galactic::SeatRejoin{}}));
            check(game.submit({{game.completed_tick(), {4}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
            check(game.submit({{game.completed_tick(), {3}, 3}, galactic::JoinBattleSide{record.id, Side::first}}));
            (void)take(game.step(executor));
            expect(game.galaxy().seat_control()->battle->resolved && game.battle()->completed_tick() == 1, "the window closed at the tactical start");
            const auto& policy = *game.battle()->controller_policy();
            const auto three = std::find_if(policy.seats.begin(), policy.seats.end(), [](const auto& row) { return row.seat.value == 3; });
            const auto four = std::find_if(policy.seats.begin(), policy.seats.end(), [](const auto& row) { return row.seat.value == 4; });
            expect(three != policy.seats.end() && three->active && three->player == 1 && four != policy.seats.end() && four->active && four->player == 2,
                "the policy follows the joins of a seat that left and returned");
            roundtrip(game, executor);
            const auto hash = game.state_sha256();
            if (workers == 1) reference[0] = hash; else expect(hash == reference[0], "leave and return in the countdown: the same bytes on 1/2/4/8 workers");
        }
        {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            check(game.submit({{game.completed_tick(), {3}, 1}, galactic::SeatLeave{}}));
            check(game.submit({{game.completed_tick(), {4}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
            (void)take(game.step(executor));
            const auto& battle = *game.galaxy().seat_control()->battle;
            expect(battle.resolved && game.battle()->completed_tick() == 1 && battle.joins.front() == galactic::BattleJoin{{3}, deadline_default}
                && battle.joins.back() == galactic::BattleJoin{{4}, Side::second},
                "the seat that left stays out; the other seat joined its side in the same window");
            roundtrip(game, executor);
            check(game.submit({{game.completed_tick(), {3}, 2}, galactic::SeatRejoin{}}));
            (void)take(game.step(executor));
            if (deadline_default == Side::stay_out) expect(!game.battle_view({3}), "a seat that left in the countdown and returned finds it stays out (no battle view)");
            else expect(take(game.battle_view({3})).perspective == side_player(deadline_default), "a seat that left in the countdown and returned finds the default side");
            roundtrip(game, executor);
            const auto hash = game.state_sha256();
            if (workers == 1) reference[1] = hash; else expect(hash == reference[1], "leave before the start: the same bytes on 1/2/4/8 workers");
        }
    }
}
// Three human peers (a third faction's player is not in the battle) agree on every tick, with the choice and with the default.
void join_three_peers_lockstep() {
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>;
    // Once with the controller policy of a campaign battle: a human on each of two factions, and a third seat joining a side.
    for (const bool controllers : {false, true}) for (const bool chooses : {true, false}) for (const auto workers : {1U, 4U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = n_sides_setup(3, true);
        auto record = conflict(config, 2);
        if (controllers) campaign_accounts(record);
        const auto tables = content(record);
        std::vector<galactic::GameCommand> commands;
        if (chooses) commands.push_back({{1, {3}, 1}, galactic::JoinBattleSide{record.id, galactic::BattleJoinSide::second}});
        auto split = lockstep::split_by_issuer<Adapter>(commands, 3);
        std::vector<Peer> peers;
        for (std::size_t index = 0; index < 3; ++index) {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
            peers.push_back({std::move(game), &executor, std::move(split[index]), {}, {}});
            if (index != 0) peers.back().before_step = [](campaign::GameSession& session, std::uint64_t) { session.scramble_storage_for_testing(); };
        }
        std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
        lockstep::Options options; options.final_tick = chooses ? 12 : 30U * galactic::galactic_frames_per_second + 12;
        options.compare_every = chooses ? 1 : 30; options.input_delay = 1; options.hold_every = 3; options.hold_rounds = 2;
        const auto report = lockstep::run<Adapter>(pointers, options);
        expect(report.agreed(), report.describe());
        for (auto& peer : peers) {
            const auto& battle = peer.session.galaxy().seat_control()->battle;
            expect(battle && battle->resolved && battle->joins.front().side
                == (chooses ? galactic::BattleJoinSide::second : deadline_default),
                "every peer holds the same decided join");
            expect(peer.session.battle() && peer.session.battle()->controller_policy().has_value() == controllers,
                "every peer runs the battle with the controller policy only when the setup has one");
        }
    }
}
// The owner's case (#8337, legacy #8082): six human sides in one galaxy. Two of them fight each other, or one fights the AI
// faction; every other human joins a side (one seat is left to the deadline default in one scenario); all peers agree on
// every tick, and the final bytes are the same on 1/2/4/8 workers. With a controller policy every human of a side
// commands part of that side's units. The loopback harness takes eight peers, so the human side cap (eight) is run as well.
void many_human_sides_lockstep() {
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>; using Side = galactic::BattleJoinSide;
    struct Scenario { std::uint32_t sides; std::uint32_t defender; bool controllers; bool deadline; };
    constexpr auto cap = static_cast<std::uint32_t>(galactic::galactic_max_human_sides);
    const std::array<Scenario, 5> scenarios{{{6, 2, false, false}, {6, 2, true, false}, {6, 7, false, false}, {6, 7, true, true}, {cap, cap + 1, true, false}}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::size_t index = 0;
        for (const auto& scenario : scenarios) {
            const auto config = n_sides_setup(scenario.sides, true, 4);
            auto record = conflict(config, scenario.defender, true);
            if (scenario.controllers) campaign_accounts(record);
            const auto tables = content(record);
            const bool human_defender = scenario.defender <= scenario.sides;
            const std::uint32_t lazy = scenario.deadline ? scenario.sides : 0; // the seat left to the deadline default
            std::map<std::uint32_t, Side> expected; // joiner seat -> the side it ends on
            std::vector<std::uint32_t> first_seats{1}, second_seats;
            if (human_defender) second_seats.push_back(scenario.defender);
            std::vector<galactic::GameCommand> commands;
            for (std::uint32_t seat = 2; seat <= scenario.sides; ++seat) {
                if (human_defender && seat == scenario.defender) continue;
                const Side side = seat == lazy ? deadline_default : seat % 2 == 1 ? Side::first : Side::second;
                expected[seat] = side;
                if (side == Side::first) first_seats.push_back(seat); else if (side == Side::second) second_seats.push_back(seat);
                if (seat != lazy) commands.push_back({{1, {seat}, 1}, galactic::JoinBattleSide{record.id, side}});
            }
            auto split = lockstep::split_by_issuer<Adapter>(commands, scenario.sides);
            std::vector<Peer> peers;
            for (std::size_t peer = 0; peer < scenario.sides; ++peer) {
                auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
                peers.push_back({std::move(game), &executor, std::move(split[peer]), {}, {}});
                if (peer != 0) peers.back().before_step = [](campaign::GameSession& session, std::uint64_t) { session.scramble_storage_for_testing(); };
            }
            std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
            lockstep::Options options; options.final_tick = scenario.deadline ? 30U * galactic::galactic_frames_per_second + 12 : 12;
            options.compare_every = scenario.deadline ? 30 : 1; options.input_delay = 1; options.hold_every = 3; options.hold_rounds = 2;
            const auto report = lockstep::run<Adapter>(pointers, options);
            expect(report.agreed(), report.describe());
            for (auto& peer : peers) {
                const auto& battle = peer.session.galaxy().seat_control()->battle;
                expect(battle && battle->resolved && peer.session.battle() && peer.session.battle()->completed_tick() > 0,
                    "every peer started the battle once the last join was in");
                if (!battle) continue;
                expect(battle->joins.size() == expected.size(), "every uninvolved human seat has a join row, and a seat of a fighting faction has none");
                for (const auto& join : battle->joins) {
                    const auto found = expected.find(join.seat.value);
                    expect(found != expected.end() && found->second == join.side, "each joiner ends on the side it chose, the lazy seat on the named default");
                }
                // #8810: the battle player each seat really has on this peer, not only the row it chose.
                const auto& bindings = peer.session.conflict()->seats;
                for (std::uint32_t seat = 1; seat <= scenario.sides; ++seat) {
                    const auto bound = std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) { return row.seat.value == seat; });
                    const bool first = std::find(first_seats.begin(), first_seats.end(), seat) != first_seats.end();
                    const bool second = std::find(second_seats.begin(), second_seats.end(), seat) != second_seats.end();
                    const std::uint32_t player = first ? 1U : second ? scenario.defender : 0U;
                    expect(bound != bindings.end() && bound->player == player,
                        "every peer binds seat " + std::to_string(seat) + " to battle player " + std::to_string(player));
                }
            }
            const auto& game = peers.front().session;
            if (scenario.controllers) {
                expect(game.battle()->controller_policy().has_value(), "the campaign battle runs with a controller policy");
                const auto& policy = *game.battle()->controller_policy();
                const std::array<std::pair<std::uint32_t, const std::vector<std::uint32_t>*>, 2> teams{{{1U, &first_seats}, {scenario.defender, &second_seats}}};
                for (const auto& [player, seats] : teams) {
                    for (const auto seat : *seats) {
                        const auto bound = std::find_if(policy.seats.begin(), policy.seats.end(), [&](const auto& row) { return row.seat.value == seat; });
                        expect(bound != policy.seats.end() && bound->active && bound->player == player, "the policy puts every human on the side it joined");
                    }
                    std::map<std::uint32_t, int> roots;
                    for (const auto& instance : game.battle()->snapshot()->instances()) if (instance.owner == player) ++roots[instance.controller_seat.value];
                    bool inside = !roots.empty();
                    for (const auto& entry : roots) inside = inside && std::find(seats->begin(), seats->end(), entry.first) != seats->end();
                    expect(inside, "the units of a side are commanded only by the humans of that side (the AI seat of a taken side stays out)");
                }
            }
            const auto hash = game.state_sha256();
            if (workers == 1) reference.push_back(hash);
            else expect(hash == reference[index], "many human sides: the same bytes on 1/2/4/8 workers");
            ++index;
        }
    }
}
// #8823 (owner rule 1): "A joiner may not choose to retreat unless they play as an AI faction that otherwise has no player."
// A joiner of a side that has a human of its own faction cannot start the side's retreat; a joiner who took over an AI side can; the
// side's own human still can. Every peer, on different worker counts inside ONE run, refuses or accepts the same orders.
void joiner_retreat_rule() {
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>; using Side = galactic::BattleJoinSide;
    const eawr::platform::ThreadWorkerAdapter one(1), four(4);
    struct Scenario { const char* name; std::uint32_t sides, defender, joiner; Side side; std::uint32_t orderer, player; bool expect_retreat; };
    const std::array<Scenario, 3> scenarios{{
        {"a joiner on a side with its own human main", 3, 2, 3, Side::first, 3, 1, false},
        {"the main of that side", 3, 2, 3, Side::first, 1, 1, true},
        {"a joiner who took over the AI side", 2, 3, 2, Side::second, 2, 3, true}}};
    for (const auto& scenario : scenarios) {
        const auto config = n_sides_setup(scenario.sides, true, 3);
        auto record = conflict(config, scenario.defender, true);
        campaign_accounts(record);
        auto tables = content(record);
        tables.retreat.emplace(); tables.retreat->rules.campaign = true;
        tables.retreat->rules.players = {{1, 2, true}, {scenario.defender, 2, true}};
        for (const auto& force : record.forces) {
            tactical::RetreatActor actor{force.id, force.owner, true, true, true, true}; actor.persistent = true;
            tables.retreat->actors.push_back(actor);
        }
        // A probe peer gives the encoding context of the started battle.
        auto probe = take(campaign::GameSession::create(config)); check(probe.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
        (void)take(probe.step(one));
        check(probe.submit({{probe.completed_tick(), {scenario.joiner}, 1}, galactic::JoinBattleSide{record.id, scenario.side}}));
        (void)take(probe.step(one));
        expect(probe.battle() && probe.battle()->completed_tick() == 1, std::string(scenario.name) + ": the battle started");
        tactical::PlayerCommand retreat{{0, scenario.player, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start},
            {scenario.orderer}, tactical::CommandOrigin::seat};
        const galactic::TacticalLayerCommand input{record.id, tactical::command_body_opcode(retreat),
            take(tactical::encode_command_body(retreat, probe.battle()->initial_setup()))};
        std::vector<galactic::GameCommand> commands;
        commands.push_back({{1, {scenario.joiner}, 1}, galactic::JoinBattleSide{record.id, scenario.side}});
        commands.push_back({{6, {scenario.orderer}, 2}, input});
        auto split = lockstep::split_by_issuer<Adapter>(commands, scenario.sides);
        std::vector<Peer> peers;
        for (std::size_t peer = 0; peer < scenario.sides; ++peer) {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
            // Peers run on different worker counts inside this one run.
            peers.push_back({std::move(game), peer % 2 == 0 ? &one : &four, std::move(split[peer]), {}, {}});
            if (peer != 0) peers.back().before_step = [](campaign::GameSession& session, std::uint64_t) { session.scramble_storage_for_testing(); };
        }
        std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
        lockstep::Options options; options.final_tick = 14; options.compare_every = 1; options.input_delay = 1;
        const auto report = lockstep::run<Adapter>(pointers, options);
        expect(report.agreed(), std::string(scenario.name) + ": all peers agree every tick: " + report.describe());
        for (auto& peer : peers) {
            bool retreating = false;
            if (peer.session.battle()) for (const auto& row : peer.session.battle()->snapshot()->retreat_views())
                if (row.player == scenario.player && row.state.phase != tactical::RetreatPhase::idle) retreating = true;
            expect(retreating == scenario.expect_retreat, std::string(scenario.name) + (scenario.expect_retreat
                ? ": the retreat starts on every peer" : ": the retreat is refused on every peer"));
        }
        expect(peers.front().session.state_sha256() == peers.back().session.state_sha256(), std::string(scenario.name) + ": equal final bytes");
    }
}
void battle_start_events() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup(); config.rules.fiscal_cycle_frames = 1;
    const auto record = conflict(config);
    auto ordinary = take(campaign::GameSession::create(config));
    auto staged = take(campaign::GameSession::create(config));
    check(staged.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
    for (auto* game : {&ordinary, &staged}) {
        check(game->submit({{0, {1}, 1}, galactic::SetSpeed{false, math::Fixed::from_raw(math::Fixed::scale)}}));
        check(game->submit({{0, {5}, 1}, galactic::JoinBattleSide{record.id, galactic::BattleJoinSide::first}}));
    }
    const auto expected = take(ordinary.step(executor));
    const auto started = take(staged.step(executor));
    expect(!staged.galaxy().seat_control()->battle->resolved,
        "battle-start event regression enters the join gate");
    const auto events = started.galaxy->events();
    for (const auto kind : {galactic::GalacticEventKind::command_executed,
        galactic::GalacticEventKind::command_rejected, galactic::GalacticEventKind::fiscal_cycle_completed})
        expect(std::any_of(events.begin(), events.end(), [kind](const auto& event) { return event.kind == kind; }),
            "battle start retains command results and fiscal events");
    expect(std::equal(events.begin(), events.end(), expected.galaxy->events().begin(), expected.galaxy->events().end()),
        "published battle-start tick retains the complete ordered galaxy event list");
    expect(started.galaxy == staged.galaxy().snapshot(), "live galaxy snapshot retains published battle-start events");
}
void unrelated_ai_activity() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup();
    for (auto& seat : config.seats) if (seat.kind == galactic::SeatKind::ai && seat.player == 4) seat.active = false;
    auto game = take(campaign::GameSession::create(config));
    for (const auto leave : {true, false}) {
        const galactic::CommandPayload payload = leave ? galactic::CommandPayload{galactic::SeatLeave{}}
            : galactic::CommandPayload{galactic::SeatRejoin{}};
        check(game.submit({{game.completed_tick(), {1}, leave ? 1U : 2U}, payload}));
        (void)take(game.step(executor));
        const auto seats = game.galaxy().seats();
        const auto unrelated = std::find_if(seats.begin(), seats.end(), [](const auto& seat) { return seat.seat_id.value == 12; });
        expect(unrelated != seats.end() && !unrelated->active, "unrelated AI-only issuer retains its configured inactive flag");
    }
    roundtrip(game, executor);
}
// WGS-P12 (#11147): nobody joins the running game from the moment a battle is staged. One human seat is left out, so there is room.
void battle_refuses_a_new_seat() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup(); config.networked_transport = true;
    std::erase_if(config.seats, [](const auto& seat) { return seat.seat_id.value == 8; });
    const auto record = conflict(config);
    auto game = take(campaign::GameSession::create(config));
    expect(static_cast<bool>(game.plan_seat_admission(1)), "without a battle a new seat is admitted");
    check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
    const auto refused = [&] {
        const auto join = game.plan_seat_admission(1);
        return !join && join.error().message.find("battle is in progress") != std::string::npos;
    };
    expect(refused(), "a staged battle refuses a new seat");
    (void)take(game.step(executor));
    expect(game.battle() != nullptr && refused(), "a running battle refuses a new seat");
}
void readiness_departure_and_return() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup(); auto record = conflict(config); auto tables = content(record);
    auto pending = take(campaign::GameSession::create(config)); check(pending.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
    (void)take(pending.step(executor));
    for (std::uint32_t seat = 5; seat <= 8; ++seat) check(pending.submit({{1, {seat}, 1}, galactic::SeatLeave{}}));
    (void)take(pending.step(executor));
    expect(pending.galaxy().seat_control()->battle->resolved
        && pending.battle()->completed_tick() == 1, "no seat left to choose closes the join");
    expect(pending.galaxy().snapshot()->events().size() == 4, "all departures publish command events in canonical order");
    roundtrip(pending, executor);

    auto versus = take(campaign::GameSession::create(config)); const auto human_battle = conflict(config, 2);
    check(versus.stage_battle(human_battle, content(human_battle), eawr::campaign::ScriptRequirement::none)); (void)take(versus.step(executor));
    expect(!versus.galaxy().seat_control()->battle, "human-versus-human battle has no other-team role choice");
    const auto stop = input(human_battle, {{0, 1, 1}, {human_battle.forces.front().id}, tactical::StopPayload{}});
    check(versus.submit({{1, {1}, 1}, galactic::SeatLeave{}}));
    check(versus.submit({{1, {1}, 2}, stop}));
    const auto tick = take(versus.step(executor));
    expect(!tick.diagnostics.empty() && versus.battle_record()->commands.empty(), "leave precedes queued tactical order in canonical sequence order");

    config.seats.push_back({{99}, 1, galactic::SeatKind::script, 0, true, 0});
    record = conflict(config); tables = content(record);
    tables.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    tables.victory.contenders = {1, 3}; tables.victory.controlled_players = {1, 3}; tables.victory.humans = {1};
    tables.victory.countdown_frames = 2;
    for (const auto& type : tables.durability.profiles) tables.victory.relevant_types.push_back(type.type_id);
    auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
    (void)take(game.step(executor));
    for (std::uint32_t seat = 5; seat <= 8; ++seat)
        check(game.submit({{1, {seat}, 1}, galactic::JoinBattleSide{record.id, galactic::BattleJoinSide::first}}));
    (void)take(game.step(executor));
    const auto defender = record.tactical.units.back().entity_id;
    const auto damage = input(record, {{0, 1, 1}, {defender}, tactical::DamagePayload{math::Fixed::from_raw(1000 * math::Fixed::scale)}});
    check(game.submit({{2, {99}, 1}, damage}));
    bool returned{};
    for (int i = 0; i < 12 && game.battle(); ++i) {
        const auto result = take(game.step(executor));
        if (result.result) {
            returned = true;
            expect(result.result->winner == 1 && result.result->forces.back().id == defender
                && result.result->forces.back().disposition == campaign::ForceDisposition::destroyed,
                "temporary ally result attributes casualties to original persistent force");
        }
    }
    expect(returned && !game.galaxy().seat_control()->battle, "ordinary battle return removes temporary roles");
    expect(game.galaxy().seat_control()->control.controllers[1].kind == galactic::FactionControl::human
        && game.galaxy().seat_control()->control.controllers[2].kind == galactic::FactionControl::ai,
        "return retains original opposing human and AI galactic controllers");
    expect(std::equal(game.galaxy().snapshot()->planets().begin(), game.galaxy().snapshot()->planets().end(), config.planets.begin()),
        "battle delegation never mutates galactic ownership");
}
void all_peers_lockstep() {
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>;
    for (const auto coop : {true, false}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers); const auto config = setup(coop);
        const auto record = conflict(config); const auto tables = content(record);
        std::vector<galactic::GameCommand> commands;
        if (!coop) for (std::uint32_t seat = 5; seat <= 8; ++seat) commands.push_back({{1, {seat}, 1},
            galactic::JoinBattleSide{record.id, seat % 2 ? galactic::BattleJoinSide::first : galactic::BattleJoinSide::second}});
        commands.push_back({{5, {1}, 1}, galactic::SeatLeave{}});
        commands.push_back({{7, {1}, 2}, galactic::SeatRejoin{}});
        auto split = lockstep::split_by_issuer<Adapter>(commands, 8);
        std::vector<Peer> peers;
        for (std::size_t index = 0; index < 8; ++index) {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, eawr::campaign::ScriptRequirement::none));
            peers.push_back({std::move(game), &executor, std::move(split[index]), {}, {}});
            if (index != 0) peers.back().before_step = [](campaign::GameSession& session, std::uint64_t) { session.scramble_storage_for_testing(); };
        }
        std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
        lockstep::Options options; options.final_tick = 12; options.compare_every = 1;
        options.input_delay = 1; options.hold_every = 3; options.hold_rounds = 2;
        const auto report = lockstep::run<Adapter>(pointers, options);
        expect(report.agreed(), report.describe());
        expect(report.total_stalls() > 0 && report.stalls.size() == 8, "all eight peers, including peers that only join a side, wait for completeness");
    }
}
void generated_controller_orders() {
    namespace auth = eawr::script::authoritative;
    const eawr::sim::InlineExecutor executor;
    const auto config = setup(); const auto record = conflict(config); const auto tables = content(record);
    const auto scheduler = [](const campaign::ConflictRecord& entry) {
        auth::SessionConfig options; options.seed = campaign::child_seed(11, entry.id);
        auth::ModuleManifest modules;
        check(modules.add("Main.lua", R"LUA(
function main()
    while true do
        Hold()
        Effect()
        coroutine.yield(true)
    end
end
Create_Thread("main")
)LUA"));
        auto scripts = take(auth::ScriptScheduler::create(options, std::move(modules)));
        for (const auto verb : {"Hold", "Effect"}) check(scripts.register_binding(verb,
            [verb](auth::BindingContext& context, const auth::ValueList&) {
                context.issue_command(verb, {});
                return eawr::core::Result<auth::ValueList>::success({});
            }));
        check(scripts.create_instance(1, "Main.lua")); return scripts;
    };
    const auto unit = record.tactical.units.back().entity_id;
    const auto configure = [unit](auth::ScriptedTacticalSession& host) {
        auto hold = host.register_verb("Hold", [unit](const auth::ScriptCommand&) {
            return eawr::core::Result<auth::TacticalOrder>::success({3, {unit}, tactical::StopPayload{}, {}});
        });
        if (!hold) return hold;
        return host.register_verb("Effect", [unit](const auth::ScriptCommand&) {
            return eawr::core::Result<auth::TacticalOrder>::success({3, {unit}, tactical::DamagePayload{math::Fixed::from_raw(math::Fixed::scale)}, {}});
        });
    };
    for (const bool takeover : {true, false}) {
        auto game = take(campaign::GameSession::create(config)); game.set_child_configurator(configure);
        check(game.stage_battle(record, tables, scheduler(record))); (void)take(game.step(executor));
        for (std::uint32_t seat = 5; seat <= 8; ++seat)
            check(game.submit({{1, {seat}, 1}, galactic::JoinBattleSide{record.id, takeover ? galactic::BattleJoinSide::second : galactic::BattleJoinSide::first}}));
        for (int i = 0; i < 5; ++i) (void)take(game.step(executor));
        const auto log = *game.battle_record();
        const auto stops = std::count_if(log.commands.begin(), log.commands.end(), [](const auto& command) { return std::holds_alternative<tactical::StopPayload>(command.payload); });
        const auto effects = std::count_if(log.commands.begin(), log.commands.end(), [](const auto& command) { return std::holds_alternative<tactical::DamagePayload>(command.payload); });
        expect((takeover ? stops == 0 : stops > 0) && effects > 0,
            "temporary human takeover suppresses generated AI orders and preserves privileged scripted effects");
        auto options = load_options(); options.configure_child = configure;
        options.scripts = [scheduler](const campaign::ConflictRecord& entry) {
            return eawr::core::Result<auth::ScriptScheduler>::success(scheduler(entry));
        };
        const auto identities = cp::game_identities(config);
        const auto bytes = take(cp::save_game_checkpoint(game, identities));
        auto restored = take(cp::load_game_checkpoint(bytes, identities, options, executor));
        for (int i = 0; i < 3; ++i)
            expect(take(restored.session.step(executor)).state_hash.get() == take(game.step(executor)).state_hash.get(),
                "restored script controller gate follows the retained join");
    }
}

struct DepartureProvider final : eawr::script::authoritative::ScriptEngine {
    explicit DepartureProvider(const tactical::PlayerId supported = 1) : supported_(supported) {}
    bool supports_battle_ai(tactical::PlayerId player) const noexcept override { return player == supported_; }
    eawr::core::Result<eawr::script::authoritative::ServiceOptions> before_service(
        const tactical::TacticalSession&, const tactical::TacticalTick&,
        eawr::script::authoritative::ScriptScheduler&) override {
        return eawr::core::Result<eawr::script::authoritative::ServiceOptions>::success({});
    }
private:
    tactical::PlayerId supported_;
};
void cooperative_departure_continuation() {
    namespace auth = eawr::script::authoritative;
    const auto scheduler = [](const campaign::ConflictRecord& record) {
        auth::SessionConfig config; config.seed = campaign::child_seed(11, record.id);
        auth::ModuleManifest manifest;
        check(manifest.add("Departure.lua", R"LUA(
function main()
    while true do
        Issue()
        coroutine.yield(true)
    end
end
Create_Thread("main")
)LUA"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        check(scripts.register_binding("Issue", [](auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command("Issue", {}); return eawr::core::Result<auth::ValueList>::success({});
        }));
        check(scripts.create_instance(1, "Departure.lua")); return scripts;
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool passive : {false, true}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = setup(true);
        std::erase_if(config.seats, [](const auto& seat) { return seat.kind == galactic::SeatKind::human && seat.seat_id.value > 2; });
        config.seat_control->controllers.front().dropout = passive ? galactic::FactionControl::passive : galactic::FactionControl::ai;
        // The saved mode's multiplayer bit owns child pause pacing.
        config.victory.emplace(); auto& context = config.victory->context;
        context.multiplayer = true; context.types.push_back({"FixturePlanet", 1});
        for (const auto& player : config.players) {
            galactic::VictoryPlayer row; row.player = player.player_id; row.faction = "Faction" + std::to_string(player.player_id);
            row.playable = true; row.human = player.player_id == 1; row.ai = !row.human; context.players.push_back(row);
            for (const auto& other : config.players)
                context.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
        }
        for (const auto& planet : config.planets) context.planets.push_back({planet.id, 1, planet.owner, planet.owner, planet.owner, false});
        auto reserve = config.fleets.front().members.front();
        reserve.id = take(galactic::GalacticSession::create(config)).next_entity_id();
        config.fleets.front().members.push_back(reserve);
        auto record = conflict(config); campaign_accounts(record);
        record.forces.push_back({reserve.id, reserve.type, 1, config.fleets.front().id, campaign::ForceRole::reinforcement});
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        record.tactical.campaign->reserves.push_back({reserve.id, reserve.type, 1, false, 0, {}});
        record.tactical.campaign->players.front().population_cap = 20;
        const auto tables = content(record);
        const auto root = record.tactical.units.front().entity_id;
        const auto configure = [root](auth::ScriptedTacticalSession& host) {
            if (auto verb = host.register_verb("Issue", [root](const auth::ScriptCommand&) {
                return eawr::core::Result<auth::TacticalOrder>::success({1, {root}, tactical::StopPayload{}, {}});
            }); !verb) return verb;
            return host.set_engine(std::make_shared<DepartureProvider>());
        };
        auto game = take(campaign::GameSession::create(config)); game.set_child_configurator(configure);
        check(game.stage_battle(record, tables, scheduler(record))); (void)take(game.step(executor));
        for (int tick = 0; tick < 3; ++tick) (void)take(game.step(executor));
        expect(game.battle_record()->commands.empty(), "human faction receives no competing provider orders");
        const auto stop = input(record, {{0, 1, 1}, {root}, tactical::StopPayload{}});
        const auto outer = game.completed_tick();
        check(game.submit({{outer, {1}, 1}, stop}));
        const auto packet = [&](std::uint32_t seat, std::uint64_t sequence, tactical::CommandPayload payload,
            std::vector<eawr::sim::EntityId> units) {
            tactical::PlayerCommand command{{0, 1, sequence}, std::move(units), std::move(payload)};
            command.origin = tactical::CommandOrigin::seat; command.issuing_seat = {seat};
            auto body = take(tactical::encode_command_body(command, game.battle()->initial_setup()));
            check(game.submit({{outer, {seat}, sequence}, galactic::TacticalLayerCommand{
                record.id, tactical::command_body_opcode(command), std::move(body)}}));
        };
        packet(1, 2, tactical::GiftPayload{{2}}, {root});
        check(game.submit({{outer, {1}, 3}, galactic::PauseGalaxy{}}));
        check(game.submit({{outer, {1}, 4}, galactic::SeatLeave{}}));
        packet(2, 1, tactical::ReinforcePayload{reserve.type, {}, reserve.id}, {});
        const auto before = game.battle()->completed_tick(); (void)take(game.step(executor));
        expect(game.child_paused() && game.battle()->completed_tick() == before,
            "leave while paused retains earlier input without advancing child");
        auto options = load_options(); options.configure_child = configure;
        options.scripts = [scheduler](const auto& entry) { return eawr::core::Result<auth::ScriptScheduler>::success(scheduler(entry)); };
        const auto identities = cp::game_identities(config);
        const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto restored = take(cp::load_game_checkpoint(saved, identities, options, executor));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved,
            "paused controller queue checkpoint round-trips canonically");
        for (auto* owner : {&game, &restored.session}) {
            check(owner->submit({{owner->completed_tick(), {2}, 2}, galactic::ResumeGalaxy{}}));
            (void)take(owner->step(executor));
            const auto log = *owner->battle_record();
            expect(log.commands.size() == 4 && std::holds_alternative<tactical::StopPayload>(log.commands[0].payload)
                && std::holds_alternative<tactical::GiftPayload>(log.commands[1].payload)
                && std::holds_alternative<tactical::BattleControlPayload>(log.commands[2].payload)
                && std::holds_alternative<tactical::ReinforcePayload>(log.commands[3].payload),
                "same-batch stop, gift, departure and call retain outer order through pause");
            expect(std::count_if(owner->battle()->snapshot()->instances().begin(), owner->battle()->snapshot()->instances().end(),
                [](const auto& unit) { return unit.owner == 1 && unit.controller_seat.value == 2; }) == 2,
                "call after departure actually creates a root for its surviving caller");
            expect(owner->battle()->snapshot()->instances().front().controller_seat.value == 2,
                "one departure gives its mobile root to remaining human");
            check(owner->submit({{owner->completed_tick(), {2}, 3}, galactic::SeatLeave{}}));
            for (int tick = 0; tick < 4; ++tick) (void)take(owner->step(executor));
        }
        expect(game.state_sha256() == restored.session.state_sha256(), "paused departure restore continues identically");
        const auto log = *game.battle_record();
        const auto engine_orders = std::count_if(log.commands.begin(), log.commands.end(), [](const auto& command) {
            return command.origin == tactical::CommandOrigin::engine && std::holds_alternative<tactical::StopPayload>(command.payload);
        });
        expect(passive ? engine_orders == 0 : engine_orders > 0, "last-human AI actually issues orders and passive provider stays passive");
        expect(game.battle()->snapshot()->instances().front().controller_seat.value == 9,
            "last human uses configured AI seat without changing faction ownership");
        auto child = take(tactical::TacticalSession::from_replay(log, tables));
        while (child.completed_tick() < log.final_tick_count) (void)take(child.step(executor));
        expect(child.state_sha256() == game.battle()->state_sha256(), "standalone child replays departures without live disconnects");
        check(game.submit({{game.completed_tick(), {1}, 5}, galactic::SeatRejoin{}})); (void)take(game.step(executor));
        expect(game.battle()->snapshot()->instances().front().controller_seat.value == 1,
            "#10602: the first human back takes the side's roots from its AI or from a passive side");
    }
    // No battle AI for the faction, no AI seat at all, and no AI seat where the room's rule keeps a dropped side passive.
    enum class Unsupported { provider, no_ai_seat, passive_dropout };
    for (const auto unsupported_case : {Unsupported::provider, Unsupported::no_ai_seat, Unsupported::passive_dropout}) {
        const bool no_ai_seat = unsupported_case != Unsupported::provider;
        const bool taken_over = unsupported_case == Unsupported::no_ai_seat;
        auto config = setup(true);
        if (unsupported_case == Unsupported::passive_dropout)
            for (auto& row : config.seat_control->controllers) if (row.player == 1) row.dropout = galactic::FactionControl::passive;
        if (no_ai_seat) std::erase_if(config.seats, [](const auto& seat) { return seat.seat_id.value == 9; });
        auto record = conflict(config); campaign_accounts(record); const auto tables = content(record);
        auto unsupported = take(campaign::GameSession::create(config));
        if (no_ai_seat) unsupported.set_child_configurator([](auth::ScriptedTacticalSession& host) {
            return host.set_engine(std::make_shared<DepartureProvider>());
        });
        check(unsupported.stage_battle(record, tables, campaign::ScriptRequirement::none));
        const eawr::sim::InlineExecutor executor; (void)take(unsupported.step(executor));
        for (std::uint32_t seat = 1; seat <= 8; ++seat)
            check(unsupported.submit({{unsupported.completed_tick(), {seat}, 1}, galactic::SeatLeave{}}));
        const auto departure = take(unsupported.step(executor));
        if (taken_over) {
            // #10600: a lobby never seats AI for a held faction, so the battle keeps its own binding for the takeover.
            expect(unsupported.battle_controller(1) == galactic::FactionControl::ai
                && unsupported.battle()->snapshot()->instances().front().controller_seat == campaign::battle_fallback_seat(1),
                "a held faction without an AI seat goes to the battle's own AI binding");
        } else {
            expect(std::any_of(departure.diagnostics.begin(), departure.diagnostics.end(), [](const auto& diagnostic) {
                return diagnostic.message.find("side stays passive") != std::string::npos;
            }), "unsupported provider or missing AI seat publishes a clear passive diagnostic");
            expect(unsupported.battle_controller(1) == galactic::FactionControl::passive
                && unsupported.battle()->snapshot()->controller_policy()->factions.front().mode == tactical::FactionController::passive
                && unsupported.battle()->snapshot()->instances().front().controller_seat.value == 8,
                "unsupported takeover preserves last controller identity under passive mode without an AI label");
        }
        for (int tick = 0; tick < 3; ++tick) (void)take(unsupported.step(executor));
        roundtrip(unsupported, executor);
        const auto log = *unsupported.battle_record();
        auto child = take(tactical::TacticalSession::from_replay(log, tables));
        while (child.completed_tick() < log.final_tick_count) (void)take(child.step(executor));
        expect(child.state_sha256() == unsupported.battle()->state_sha256(),
            "unsupported passive side keeps stepping and reproduces through replay and checkpoint");
    }
}
void cooperative_departure_lockstep() {
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>;
    for (const auto peer_count : {2U, 4U, 8U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers); const auto config = setup(true);
        auto record = conflict(config); campaign_accounts(record); const auto tables = content(record);
        std::vector<galactic::GameCommand> commands{{{3, {1}, 1}, galactic::SeatLeave{}}};
        auto split = lockstep::split_by_issuer<Adapter>(commands, peer_count); std::vector<Peer> peers;
        for (std::uint32_t index = 0; index < peer_count; ++index) {
            auto game = take(campaign::GameSession::create(config)); check(game.stage_battle(record, tables, campaign::ScriptRequirement::none));
            peers.push_back({std::move(game), &executor, std::move(split[index]), {}, {}});
            if (index) peers.back().before_step = [](auto& session, std::uint64_t) { session.scramble_storage_for_testing(); };
        }
        std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
        lockstep::Options options; options.final_tick = 8; options.compare_every = 1; options.input_delay = 1;
        const auto report = lockstep::run<Adapter>(pointers, options); expect(report.agreed(), report.describe());
    }
}

// #6165: a human who joined a battle side leaves the game while the battle runs. Players 1 (seat 1) and 5 (the AI, seat 5) fight;
// seats 2 to 4 belong to factions outside the battle. Each case is saved and restored before and after the leave.
void joiner_departure_mid_battle() {
    using Side = galactic::BattleJoinSide;
    static constexpr tactical::PlayerId ai_player = 5;
    const auto configure = [](eawr::script::authoritative::ScriptedTacticalSession& host) {
        return host.set_engine(std::make_shared<DepartureProvider>(ai_player));
    };
    auto options = load_options(); options.configure_child = configure;
    using Seats = std::vector<std::uint32_t>;
    struct Case {
        const char* name;
        std::vector<std::pair<std::uint32_t, Side>> choices;
        std::uint32_t leaver;
        std::array<Seats, 2> before, after; // the seats that command units of player 1 and of player 5
        bool ai_returns;
        bool gifts;
    };
    const std::vector<Case> cases{
        {"a teammate's joiner leaves", {{2, Side::first}}, 2, {Seats{1, 2}, Seats{5}}, {Seats{1}, Seats{5}}, false, false},
        {"the side's own human leaves its joiner", {{2, Side::first}}, 1, {Seats{1, 2}, Seats{5}}, {Seats{2}, Seats{5}}, false, false},
        {"the only joiner of the AI side leaves", {{2, Side::second}}, 2, {Seats{1}, Seats{2}}, {Seats{1}, Seats{5}}, true, false},
        {"one of two joiners of the AI side leaves", {{2, Side::second}, {3, Side::second}}, 2, {Seats{1}, Seats{2, 3}}, {Seats{1}, Seats{3}}, false, false},
        {"a watcher leaves", {{2, Side::first}, {3, Side::spectate}}, 3, {Seats{1, 2}, Seats{5}}, {Seats{1, 2}, Seats{5}}, false, false},
        {"a joiner leaves after gifts both ways", {{2, Side::first}}, 2, {Seats{1, 2}, Seats{5}}, {Seats{1}, Seats{5}}, false, true},
    };
    for (const auto& row : cases) {
        const std::string label = std::string(row.name) + ": ";
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto config = n_sides_setup(4, true, 4);
            auto record = conflict(config, ai_player, true); campaign_accounts(record);
            auto game = take(campaign::GameSession::create(config)); game.set_child_configurator(configure);
            check(game.stage_battle(record, content(record), campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            const auto commanders = [&](const tactical::PlayerId player) {
                std::map<std::uint32_t, std::vector<eawr::sim::EntityId>> out;
                const auto snapshot = game.battle()->snapshot();
                for (const auto& unit : snapshot->instances())
                    if (unit.owner == player) out[unit.controller_seat.value].push_back(unit.entity_id);
                return out;
            };
            const auto commanding_seats = [&] {
                std::array<Seats, 2> out;
                for (const auto& entry : commanders(1)) out[0].push_back(entry.first);
                for (const auto& entry : commanders(ai_player)) out[1].push_back(entry.first);
                return out;
            };
            for (const auto& [seat, side] : row.choices)
                check(game.submit({{game.completed_tick(), {seat}, 1}, galactic::JoinBattleSide{record.id, side}}));
            for (int tick = 0; tick < 3; ++tick) (void)take(game.step(executor));
            expect(commanding_seats() == row.before, label + "the joiners command their share of the side they joined");
            const auto gift = [&](const std::uint32_t from, const std::uint32_t to, const eawr::sim::EntityId unit) {
                tactical::PlayerCommand command{{0, 1, 2}, {unit}, tactical::GiftPayload{{to}}};
                command.origin = tactical::CommandOrigin::seat; command.issuing_seat = {from};
                auto body = take(tactical::encode_command_body(command, game.battle()->initial_setup()));
                check(game.submit({{game.completed_tick(), {from}, 2}, galactic::TacticalLayerCommand{
                    record.id, tactical::command_body_opcode(command), std::move(body)}}));
                (void)take(game.step(executor));
                const auto held = commanders(1)[to];
                expect(std::find(held.begin(), held.end(), unit) != held.end(), label + "a gifted unit answers to its new commander");
            };
            if (row.gifts) {
                const auto unit = commanders(1)[2].front();
                gift(2, 1, unit);
                gift(1, 2, unit);
            }
            roundtrip(game, executor, options);
            const auto units_before = std::array{commanders(1), commanders(ai_player)};
            const auto hand_overs = [&] {
                const auto log = *game.battle_record();
                return std::count_if(log.commands.begin(), log.commands.end(), [](const auto& command) {
                    return std::holds_alternative<tactical::BattleControlPayload>(command.payload); });
            };
            const auto hand_overs_before = hand_overs();
            check(game.submit({{game.completed_tick(), {row.leaver}, 9}, galactic::SeatLeave{}}));
            const auto left = take(game.step(executor));
            expect(left.diagnostics.empty(), label + "the leave is applied without a complaint");
            (void)take(game.step(executor));
            const bool watcher = row.before == row.after;
            expect(commanding_seats() == row.after, label + "the units go to who is left on that side");
            expect(hand_overs() == hand_overs_before + (watcher ? 0 : 1), label + "one hand-over for a side that lost a commander, none for a watcher");
            if (watcher) expect(std::array{commanders(1), commanders(ai_player)} == units_before, label + "no unit changes hands");
            const bool human_on_ai_side = !row.ai_returns && row.choices.front().second == Side::second;
            expect(game.battle_controller(ai_player) == (human_on_ai_side ? galactic::FactionControl::human : galactic::FactionControl::ai),
                label + "the AI commands its side only without a human on it");
            const auto& seats = game.conflict()->seats;
            expect(std::none_of(seats.begin(), seats.end(), [&](const auto& bound) { return bound.seat.value == row.leaver && bound.player != 0; })
                && std::any_of(seats.begin(), seats.end(), [&](const auto& bound) { return bound.seat.value == 5 && bound.player == ai_player; })
                    == !human_on_ai_side,
                label + "the battle's seat list follows");
            roundtrip(game, executor, options);
            if (workers == 1) reference = game.state_sha256();
            else expect(game.state_sha256() == reference, label + "the same bytes on 1/2/4/8 workers");
        }
    }
    // The hand-back to the AI on two peers: every tick agrees.
    using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = n_sides_setup(2, true, 4);
        auto record = conflict(config, 3, true); campaign_accounts(record); const auto tables = content(record);
        const std::vector<galactic::GameCommand> commands{
            {{1, {2}, 1}, galactic::JoinBattleSide{record.id, Side::second}}, {{5, {2}, 2}, galactic::SeatLeave{}}};
        auto split = lockstep::split_by_issuer<Adapter>(commands, 2);
        std::vector<Peer> peers;
        for (std::size_t index = 0; index < 2; ++index) {
            auto game = take(campaign::GameSession::create(config));
            game.set_child_configurator([](eawr::script::authoritative::ScriptedTacticalSession& host) {
                return host.set_engine(std::make_shared<DepartureProvider>(3));
            });
            check(game.stage_battle(record, tables, campaign::ScriptRequirement::none));
            peers.push_back({std::move(game), &executor, std::move(split[index]), {}, {}});
            if (index) peers.back().before_step = [](auto& session, std::uint64_t) { session.scramble_storage_for_testing(); };
        }
        std::vector<Peer*> pointers; for (auto& peer : peers) pointers.push_back(&peer);
        lockstep::Options run; run.final_tick = 12; run.compare_every = 1; run.input_delay = 1; run.hold_every = 3; run.hold_rounds = 2;
        const auto report = lockstep::run<Adapter>(pointers, run); expect(report.agreed(), report.describe());
        for (auto& peer : peers) {
            const auto snapshot = peer.session.battle()->snapshot();
            const auto& units = snapshot->instances();
            const auto log = *peer.session.battle_record();
            expect(peer.session.battle_controller(3) == galactic::FactionControl::ai
                && std::any_of(log.commands.begin(), log.commands.end(), [](const auto& command) {
                    return std::holds_alternative<tactical::BattleControlPayload>(command.payload); })
                && std::all_of(units.begin(), units.end(), [](const auto& unit) { return unit.owner != 3 || unit.controller_seat.value == 3; }),
                "both peers give the side of the joiner who left back to its AI");
        }
    }
}

// ADR-020: one synthetic corpus crosses the parent, child, restore and peer paths.
void cooperative_cross_path_corpus() {
    for (const bool versus : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 1 ? 8 : 1);
            auto config = setup(!versus);
            std::erase_if(config.seats, [versus](const auto& seat) {
                return seat.kind == galactic::SeatKind::human && seat.seat_id.value != 1 && seat.seat_id.value != 2
                    && (!versus || (seat.seat_id.value != 5 && seat.seat_id.value != 6));
            });
            const auto defender = versus ? 2U : 3U;
            const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
            config.rules.maximum_fleet_movement_distance = fixed(5000);
            config.fleet_control.emplace();
            config.fleet_control->types = {{1000, false, true, false}};
            config.movement.emplace();
            config.movement->mode_modifier = fixed(1);
            config.movement->types = {{1000, fixed(2), fixed(100), 0, true, false, false, false}};
            for (const auto& player : config.players) {
                config.movement->players.push_back({player.player_id, fixed(1), fixed(3), false});
                for (const auto& planet : config.planets)
                    config.movement->access.push_back({player.player_id, planet.id, true, false});
            }
            for (const auto& planet : config.planets) config.movement->planets.push_back({planet.id, fixed(1), false});
            for (auto& fleet : config.fleets) if (fleet.owner == 1 || fleet.owner == defender)
                fleet.orbit = config.planets.front().id;
            config.player_economy.emplace();
            for (const auto& player : config.players)
                config.player_economy->players.push_back({player.player_id, {}, {}, 0, 0});
            auto next = take(galactic::GalacticSession::create(config)).next_entity_id();
            for (auto& fleet : config.fleets) if (fleet.owner == 1 || fleet.owner == defender) {
                const auto member = fleet.members.front();
                for (int i = 0; i < 3; ++i) { auto extra = member; extra.id = next++; fleet.members.push_back(extra); }
            }
            auto record = conflict(config, defender);
            for (const auto& fleet : config.fleets) if (fleet.owner == 1 || fleet.owner == defender) {
                const auto& root = fleet.members[1];
                record.forces.push_back({root.id, root.type, fleet.owner, fleet.id});
                record.tactical.units.push_back({root.id, root.type, fleet.owner});
            }
            const auto by_id = [](const auto& a, const auto& b) { return a.id < b.id; };
            std::sort(record.forces.begin(), record.forces.end(), by_id);
            std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
            campaign_accounts(record);
            expect(!record.tactical.controllers, "P7 fixture supplies no opt-in controller policy");
            for (auto& account : record.tactical.campaign->players) account.population_cap = 20;
            for (const auto& fleet : config.fleets) if (fleet.owner == 1 || (versus && fleet.owner == defender))
                for (std::size_t i = 2; i < 4; ++i) {
                    const auto& reserve = fleet.members[i];
                    record.forces.push_back({reserve.id, reserve.type, fleet.owner, fleet.id, campaign::ForceRole::reinforcement});
                    record.tactical.campaign->reserves.push_back({reserve.id, reserve.type, fleet.owner, false, 0, {}});
                }
            std::sort(record.forces.begin(), record.forces.end(), by_id);
            auto tables = content(record);
            tables.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
            tables.victory.contenders = {1, defender}; tables.victory.controlled_players = {1, defender};
            tables.victory.humans = {1}; if (versus) tables.victory.humans.push_back(defender);
            tables.victory.countdown_frames = 2;
            for (const auto& profile : tables.durability.profiles) tables.victory.relevant_types.push_back(profile.type_id);
            tables.motion.rules.arc_degrees = fixed(30); tables.motion.rules.expansion_distance = fixed(10);
            for (const auto& profile : tables.durability.profiles)
                tables.motion.profiles.push_back({profile.type_id, fixed(1), fixed(1), fixed(1), fixed(1), fixed(1)});
            tables.retreat.emplace(); tables.retreat->rules.campaign = true;
            tables.retreat->rules.players = {{1, 2, true}, {defender, 2, true}};
            for (const auto& force : record.forces) {
                tactical::RetreatActor actor{force.id, force.owner, true, true, true, true}; actor.persistent = true;
                tables.retreat->actors.push_back(actor);
            }
            auto load = load_options();
            load.content = [tables](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(tables); };
            auto game = take(campaign::GameSession::create(config));
            check(game.stage_battle(record, tables, campaign::ScriptRequirement::none));
            std::vector<std::string> hashes;
            const auto step = [&] { auto tick = take(game.step(executor)); hashes.push_back(tick.state_hash.get()); return tick; };
            (void)step();
            expect(game.battle()->controller_policy().has_value(), "P7 two humans on a side enable splitting without an option");
            const auto issue = [&](std::uint32_t seat, tactical::PlayerId player, std::uint64_t sequence,
                                   std::vector<eawr::sim::EntityId> units, tactical::CommandPayload payload) {
                tactical::PlayerCommand command{{0, player, sequence}, std::move(units), std::move(payload), {seat}, tactical::CommandOrigin::seat};
                auto body = take(tactical::encode_command_body(command, game.battle()->initial_setup()));
                check(game.submit({{game.completed_tick(), {seat}, sequence}, galactic::TacticalLayerCommand{
                    record.id, tactical::command_body_opcode(command), std::move(body)}}));
            };
            for (const auto& fleet : config.fleets) if (fleet.owner == 1 || (versus && fleet.owner == defender)) {
                const auto seat = fleet.owner == 1 ? 1U : 5U;
                const auto units = game.battle()->units();
                for (const auto caller : {seat, seat + 1}) expect(std::count_if(units.begin(), units.end(), [&](const auto& unit) {
                    return unit.owner == fleet.owner && unit.controller_seat.value == caller;
                }) == 1, "P7 deployed roots split between both callers on each human side");
                for (std::size_t i = 2; i < 4; ++i) issue(seat + static_cast<std::uint32_t>(i - 2), fleet.owner, 1, {},
                    tactical::ReinforcePayload{fleet.members[i].type, {}, fleet.members[i].id});
            }
            (void)step();
            for (const auto& fleet : config.fleets) if (fleet.owner == 1 || (versus && fleet.owner == defender)) {
                const auto seat = fleet.owner == 1 ? 1U : 5U;
                const auto units = game.battle()->units();
                for (std::size_t i = 2; i < 4; ++i) {
                    const auto born = std::find_if(units.begin(), units.end(), [&](const auto& unit) { return unit.entity_id == fleet.members[i].id; });
                    expect(born != units.end() && born->owner == fleet.owner && born->controller_seat.value == seat + i - 2,
                        "P7 both persistent reserve arrivals retain their distinct callers");
                }
                issue(seat, fleet.owner, 2, {fleet.members[2].id}, tactical::GiftPayload{{seat + 1}});
            }
            (void)step();
            for (const auto& fleet : config.fleets) if (fleet.owner == 1 || (versus && fleet.owner == defender)) {
                const auto units = game.battle()->units();
                const auto gifted = std::find_if(units.begin(), units.end(), [&](const auto& unit) { return unit.entity_id == fleet.members[2].id; });
                expect(gifted != units.end() && gifted->controller_seat.value == (fleet.owner == 1 ? 2U : 6U),
                    "P7 gift transfers the called-in root before departure redistribution");
            }
            for (const auto seat : {1U, 5U}) if (seat == 1 || versus)
                check(game.submit({{game.completed_tick(), {seat}, 3}, galactic::SeatLeave{}}));
            (void)step();
            for (const auto& unit : game.battle()->units()) if (unit.owner == 1 || versus)
                expect(unit.controller_seat.value == (unit.owner == 1 ? 2U : 6U), "P7 gifts and departure consolidate mobile control within each faction");
            const auto identities = cp::game_identities(config);
            const auto saved = take(cp::save_game_checkpoint(game, identities));
            auto restored = take(cp::load_game_checkpoint(saved, identities, load, other));
            expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "P7 restore never re-splits consolidated roots");
            const auto child_bytes = take(tactical::write_replay(*game.battle_record()));
            auto child = take(tactical::TacticalSession::from_replay(take(tactical::parse_replay(child_bytes)), tables));
            while (child.completed_tick() < game.battle()->completed_tick()) (void)take(child.step(other));
            expect(child.state_sha256() == game.battle()->state_sha256(), "P7 standalone child reproduces calls, gifts and departures");
            tactical::PlayerCommand retreat{{0, 1, 4}, {}, tactical::RetreatPayload{tactical::RetreatAction::start},
                {2}, tactical::CommandOrigin::seat};
            const galactic::TacticalLayerCommand retreat_input{record.id, tactical::command_body_opcode(retreat),
                take(tactical::encode_command_body(retreat, game.battle()->initial_setup()))};
            for (auto* owner : {&game, &restored.session}) check(owner->submit({{owner->completed_tick(), {2}, 4}, retreat_input}));
            std::optional<campaign::BattleResult> result;
            for (int i = 0; i < 600 && game.battle(); ++i) {
                const auto tick = step(), resumed = take(restored.session.step(other));
                expect(tick.state_hash.get() == resumed.state_hash.get() && tick.result == resumed.result,
                    "P7 restored continuation matches every live digest and faction result");
                if (tick.result) result = tick.result;
            }
            expect(result && result->winner == defender && !game.battle(), "P7 integrated corpus reaches ordinary faction retreat return");
            const auto returned_child = take(tactical::parse_replay(take(tactical::write_replay(*game.battle_record()))));
            auto full_child = take(tactical::TacticalSession::from_replay(returned_child, tables));
            while (full_child.completed_tick() < returned_child.final_tick_count) (void)take(full_child.step(other));
            const auto surviving_units = full_child.units();
            expect(std::count_if(surviving_units.begin(), surviving_units.end(), [](const auto& unit) {
                return unit.owner == 1;
            }) == 4, "P7 full standalone child retains both deployed and both called-in faction survivors at return");
            expect(game.galaxy().canonical_state_bytes() == restored.session.galaxy().canonical_state_bytes(),
                "P7 restored fleets, accounts and population return identically");
            for (const auto& fleet : game.galaxy().snapshot()->fleets()) for (const auto& member : fleet.members)
                if (std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& force) { return force.id == member.id && force.owner == 1; }))
                    expect(fleet.owner == 1, "P7 gifted and called-in survivors retain original faction ownership");
            auto replayed = take(campaign::GameSession::from_recording(game.recording(), load.content, {}, campaign::ScriptRequirement::none));
            for (const auto& hash : hashes) expect(take(replayed.step(other)).state_hash.get() == hash, "P7 GC replay matches every live lifecycle digest");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "P7 cross-path corpus agrees on 1/2/4/8 entity workers");
            using Adapter = lockstep::GameSessionAdapter; using Peer = lockstep::Peer<Adapter>;
            auto split = lockstep::split_by_issuer<Adapter>(game.record().commands, 2);
            std::vector<Peer> peers;
            for (std::size_t index = 0; index < 2; ++index) {
                auto peer = take(campaign::GameSession::create(config)); check(peer.stage_battle(record, tables, campaign::ScriptRequirement::none));
                peers.push_back({std::move(peer), index == 0 ? &executor : &other, std::move(split[index]), {}, {}});
                if (index) peers.back().before_step = [](auto& session, std::uint64_t) { session.scramble_storage_for_testing(); };
            }
            std::vector<Peer*> pointers{&peers[0], &peers[1]};
            lockstep::Options options; options.final_tick = game.completed_tick(); options.compare_every = 1; options.input_delay = 1;
            const auto report = lockstep::run<Adapter>(pointers, options); expect(report.agreed(), report.describe());
            expect(peers[0].session.state_sha256() == game.state_sha256(), "P7 two-peer corpus reaches live faction-return digest");
        }
    }
}

void campaign_battle_debug_permission() {
    const eawr::sim::InlineExecutor executor;
    for (const auto& [networked, allowed] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}}) {
        auto config = n_sides_setup(1, false);
        config.networked_transport = networked;
        config.debug_commands = allowed;
        auto record = conflict(config, 2);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, content(record), campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        expect(game.battle()->initial_setup().debug_permitted == (!networked || allowed),
            "campaign battle permits local single-player and obeys the multiplayer switch");
    }
}

void cooperative_no_human_and_solo() {
    const eawr::sim::InlineExecutor executor;
    for (const auto mode : {0, 1, 2}) {
        const bool no_human = mode == 2, versus = mode == 1;
        auto config = setup(!versus);
        std::erase_if(config.seats, [no_human](const auto& seat) { return no_human && seat.kind == galactic::SeatKind::human; });
        for (auto& seat : config.seats) if (seat.kind == galactic::SeatKind::human)
            seat.active = seat.seat_id.value == 1 || (versus && seat.seat_id.value == 5);
        if (no_human) {
            config.seat_control->teams.clear();
            for (auto& controller : config.seat_control->controllers) controller.kind = galactic::FactionControl::ai;
            for (auto& seat : config.seats) seat.active = true;
        }
        auto record = conflict(config, versus ? 2U : 3U);
        campaign_accounts(record);
        const auto tables = content(record);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, tables, campaign::ScriptRequirement::none)); (void)take(game.step(executor));
        // #10601: one human on each side has a policy, so that a side whose player drops can go to the AI.
        if (versus) {
            expect(game.battle()->controller_policy().has_value(), "#10601 one human per side carries a controller policy");
            continue;
        }
        for (const auto& unit : game.battle()->units())
            expect(unit.controller_seat.value == 0 && unit.control == tactical::UnitControl::none,
                "P7 no-human and solo sides preserve the policy-off faction command model");
        expect(!game.battle()->controller_policy(), "P7 no-human and human-AI battles do not enable a controller policy");
        auto expected = record.tactical; expected.seed = campaign::child_seed(config.seed, record.id);
        expected.debug_permitted = galactic::debug_console_permitted(config);
        expect(game.battle()->initial_setup() == expected,
            "policy-off GC entry preserves every setup field apart from its existing child seed");
        auto supplied = record;
        supplied.tactical.controllers.emplace();
        for (auto& unit : supplied.tactical.units) { unit.controller_seat = {77}; unit.control = tactical::UnitControl::mobile; }
        auto ignored = take(campaign::GameSession::create(config));
        check(ignored.stage_battle(supplied, tables, campaign::ScriptRequirement::none)); (void)take(ignored.step(executor));
        expect(ignored.state_sha256() == game.state_sha256(), "old opt-in flags and assignments cannot enable a solo policy");
        roundtrip(game, executor);
        auto skirmish = record.tactical; skirmish.controllers.reset(); skirmish.campaign.reset();
        for (auto& unit : skirmish.units) { unit.controller_seat = {}; unit.control = tactical::UnitControl::none; }
        auto ordinary = take(tactical::TacticalSession::create(skirmish));
        expect(!ordinary.controller_policy(), "P7 standalone skirmish never enables cooperative splitting");
        (void)take(ordinary.step(executor));
        const auto bytes = take(tactical::write_replay(ordinary.record()));
        auto replayed = take(tactical::TacticalSession::from_replay(take(tactical::parse_replay(bytes))));
        (void)take(replayed.step(executor));
        expect(ordinary.state_sha256() == replayed.state_sha256()
            && take(tactical::write_replay(replayed.record())) == bytes, "P7 policy-off skirmish retains canonical replay bytes and digest");
    }
}

void controller_provenance() {
    const eawr::sim::InlineExecutor executor;
    const auto config = setup(true);
    auto record = conflict(config);
    record.tactical.campaign.emplace();
    for (const auto id : {record.invader, record.defender}) {
        tactical::EconomyPlayer row; row.player = id; row.credit_cap = math::Fixed{};
        record.tactical.campaign->players.push_back(row);
    }
    tactical::BattleControllerPolicy policy;
    for (const auto& seat : config.seats)
        if (seat.active && (seat.player == record.invader || seat.player == record.defender))
            policy.seats.push_back({seat.seat_id, seat.player, seat.kind, true});
    policy.factions = {{record.invader, tactical::FactionController::humans}, {record.defender, tactical::FactionController::ai}};
    record.tactical.controllers = policy;
    for (auto& unit : record.tactical.units) {
        unit.control = tactical::UnitControl::mobile;
        unit.controller_seat = unit.owner == record.invader ? galactic::SeatId{1} : galactic::SeatId{8 + record.defender};
    }
    auto game = take(campaign::GameSession::create(config));
    check(game.stage_battle(record, content(record), campaign::ScriptRequirement::none));
    (void)take(game.step(executor));
    const auto unit = record.tactical.units.front().entity_id;
    const auto order = input(record, {{0, record.invader, 77}, {unit}, tactical::StopPayload{}});
    check(game.submit({{game.completed_tick(), {2}, 1}, order}));
    (void)take(game.step(executor));
    const auto child = game.battle_record();
    expect(child && !child->commands.empty() && child->commands.back().issuing_seat.value == 2
        && child->commands.back().origin == tactical::CommandOrigin::seat,
        "authenticated outer seat survives canonical child routing and recording");
    if (child) {
        const auto bytes = take(tactical::write_replay(*child));
        expect(take(tactical::parse_replay(bytes)).commands == child->commands, "standalone child replay retains seat provenance");
    }
    auto forged = order;
    tactical::PlayerCommand command{{0, record.invader, 88}, {unit}, tactical::StopPayload{}};
    command.issuing_seat = {1}; command.origin = tactical::CommandOrigin::seat;
    forged.body = take(tactical::encode_command_body(command, record.tactical));
    expect(!game.submit({{game.completed_tick(), {2}, 2}, forged}), "nested controller cannot impersonate a teammate");
    command.issuing_seat = {}; command.origin = tactical::CommandOrigin::engine;
    forged.body = take(tactical::encode_command_body(command, record.tactical));
    expect(!game.submit({{game.completed_tick(), {2}, 2}, forged}), "human nested body cannot select trusted engine origin");
    roundtrip(game, executor);
}
// TM-04/#5355: a rejoin that makes the session multi-human lowers 4x fast forward to the shared 2x, deterministically.
void rejoin_ends_fast_forward() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup(true);
    for (auto& seat : config.seats) if (seat.kind == galactic::SeatKind::human && seat.seat_id.value > 1) seat.active = false;
    auto live = take(galactic::GalacticSession::create(config));
    const auto fast = math::Fixed::from_raw(galactic::fast_forward_factor_raw);
    check(live.submit({{0, {1}, 1}, galactic::SetSpeed{false, fast}}));
    check(live.submit({{0, {1}, 2}, galactic::SetSpeed{true, fast}}));
    (void)take(live.step(executor));
    expect(live.clock().strategic_speed == fast && live.clock().tactical_speed == fast, "one active human keeps fast forward");
    check(live.submit({{1, {2}, 1}, galactic::SeatRejoin{}}));
    const auto tick = take(live.step(executor));
    const auto changed = std::count_if(tick.snapshot->events().begin(), tick.snapshot->events().end(),
        [](const galactic::GalacticEvent& event) { return event.kind == galactic::GalacticEventKind::speed_changed; });
    expect(live.clock().strategic_speed.raw() == galactic::multiplayer_speed_max_raw
        && live.clock().tactical_speed.raw() == galactic::multiplayer_speed_max_raw && changed == 2,
        "a second human rejoining lowers the strategic and the battle speed to the shared 2x");
    std::string last;
    for (int index = 0; index < 5; ++index) last = take(live.step(executor)).state_sha256;
    auto replayed = take(galactic::GalacticSession::from_replay(live.record()));
    std::string again;
    for (int index = 0; index < 7; ++index) again = take(replayed.step(executor)).state_sha256;
    expect(again == last && replayed.clock().strategic_speed.raw() == galactic::multiplayer_speed_max_raw
        && replayed.clock().tactical_speed.raw() == galactic::multiplayer_speed_max_raw,
        "the reset replays to the same state hash");
}
// #9635: in a multiplayer room an uninvolved human seat stays out from the first tick (no wait for the join deadline), may switch
// between stay_out and spectate as often as it likes until the battle starts, and its choice is the same agreed command on every
// peer. Joining a fighting side stays one decision; nothing changes after the tactical start.
void stay_out_default_and_toggle() {
    using Side = galactic::BattleJoinSide;
    // The replay bytes of the new value.
    for (const auto side : {Side::stay_out, Side::spectate}) {
        const galactic::CommandPayload payload = galactic::JoinBattleSide{11, side};
        expect(galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_join_side,
                   galactic::encode_payload(payload)) == payload, "the join command replays its stay_out / spectate value");
    }
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = n_sides_setup(2, true, 3); config.networked_transport = true;
        auto record = conflict(config, 3, true); campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        const auto row_of = [&](const std::uint32_t seat) {
            const auto& joins = game.galaxy().seat_control()->battle->joins;
            return std::find_if(joins.begin(), joins.end(), [&](const auto& value) { return value.seat.value == seat; })->side;
        };
        const auto bound = [&](const std::uint32_t seat) {
            const auto found = std::find_if(game.conflict()->seats.begin(), game.conflict()->seats.end(), [&](const auto& value) { return value.seat.value == seat; });
            return found == game.conflict()->seats.end() ? tactical::PlayerId{99} : found->player;
        };
        const auto last_reason = [&] { return game.galaxy().snapshot()->events().front().reason; };
        const auto opened = *game.galaxy().seat_control()->battle;
        expect(opened.resolved && !opened.ready_resolved && opened.joins.size() == 1 && row_of(2) == Side::stay_out
            && opened.ready.size() == 1 && opened.ready.front().seat.value == 1,
            "the uninvolved seat stays out from the start: no open join, no deadline to wait for");
        expect(bound(2) == 0 && !game.battle_view({2}) && game.battle()->completed_tick() == 0, "it has no battle player and the child loads for the fighter");
        std::uint32_t sequence = 0;
        const auto choose = [&](const Side side) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
        };
        choose(Side::spectate);
        expect(row_of(2) == Side::spectate && bound(2) == 0 && game.galaxy().seat_control()->battle->ready.size() == 1
            && !game.galaxy().seat_control()->battle->ready_resolved, "the button switches to spectating; it is no fighter and holds nothing");
        choose(Side::stay_out);
        expect(row_of(2) == Side::stay_out, "pressing again switches back to staying out");
        choose(Side::spectate);
        roundtrip(game, executor);
        expect(row_of(2) == Side::spectate && !game.galaxy().seat_control()->battle->ready_resolved, "the choice survives a checkpoint");
        check(game.submit({{game.completed_tick(), {1}, 1}, galactic::JoinBattleSide{record.id, Side::spectate}}));
        (void)take(game.step(executor));
        expect(last_reason() == galactic::GalacticRejectReason::not_authorized, "a fighting seat has no choice to make");
        check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id + 1, Side::stay_out}}));
        (void)take(game.step(executor));
        expect(row_of(2) == Side::spectate, "a stale conflict id changes nothing");
        check(game.submit({{game.completed_tick(), {1}, 2}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready_resolved && game.completed_tick() < opened.deadline_tick,
            "the fighter's report starts the battle long before the join deadline");
        (void)take(game.step(executor));
        expect(game.battle()->completed_tick() >= 1 && row_of(2) == Side::spectate && bound(2) == 0,
            "the spectator is finalised at the tactical start: still no battle player, the row says spectate");
        // Owner 12-08 (#9966): the bystander's stay_out / spectate switch stays open for the whole battle, a fighting join does not.
        for (const auto side : {Side::first, Side::second}) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
            expect(last_reason() == galactic::GalacticRejectReason::not_authorized && row_of(2) == Side::spectate && bound(2) == 0,
                "a fighting join is refused once the battle has started");
        }
        for (const auto side : {Side::stay_out, Side::spectate, Side::stay_out}) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
            expect(row_of(2) == side && bound(2) == 0 && game.battle()->completed_tick() >= 1,
                "stay_out and spectate still switch while the battle runs; the seat stays unbound");
        }
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash; else expect(hash == reference, "the toggles replay to the same hash on 1/2/4/8 workers");
    }
    {   // A seat that joins a side is final: no way back to stay_out, and switching to the other side is refused.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true, 3); config.networked_transport = true;
        auto record = conflict(config, 3, true); campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        std::uint32_t sequence = 0;
        for (const auto side : {Side::spectate, Side::second, Side::stay_out, Side::first}) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
        }
        const auto& battle = *game.galaxy().seat_control()->battle;
        expect(battle.joins.front().side == Side::second && battle.ready.size() == 2 && !battle.ready_resolved
            && game.galaxy().snapshot()->events().front().reason == galactic::GalacticRejectReason::not_authorized,
            "a joined side never changes, and the joiner is a readiness participant");
    }
    {   // A room without the gate (test harnesses): the same rules, the window is the tick that starts the tactical child.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true, 3);
        auto record = conflict(config, 3, true); campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        expect(!game.galaxy().seat_control()->battle->resolved && game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out,
            "without a readiness gate the seat stays out from the first tick too: no open join");
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::JoinBattleSide{record.id, Side::spectate}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->resolved && game.galaxy().seat_control()->battle->joins.front().side == Side::spectate
            && game.battle()->completed_tick() == 1, "the choice is accepted until the tactical start, which closes the window");
        check(game.submit({{game.completed_tick(), {2}, 2}, galactic::JoinBattleSide{record.id, Side::stay_out}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out,
            "the stay_out / spectate switch stays open after the tactical start (#9966)");
        check(game.submit({{game.completed_tick(), {2}, 3}, galactic::JoinBattleSide{record.id, Side::first}}));
        (void)take(game.step(executor));
        expect(game.galaxy().snapshot()->events().front().reason == galactic::GalacticRejectReason::not_authorized
            && game.galaxy().seat_control()->battle->joins.front().side == Side::stay_out, "a fighting join is refused after the tactical start");
    }
}
// Owner 12-08: the side choice has a timeout (the battle's deadline tick). A fighting join (first / second) is accepted up to the
// tick before it and refused from that tick on, the same on every peer because the command's lockstep tick decides, never wall
// clock time. stay_out <-> spectate stay open until the battle starts. The race case: a click sent just before the timeout
// that reaches the lockstep tick after it.
void late_join_refused_after_deadline() {
    using Side = galactic::BattleJoinSide;
    std::map<std::string, std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        // offset: the lockstep tick of the join relative to the deadline tick (-1 = one tick before, 0 = at it, +5 = well after).
        for (const int offset : {-1, 0, 1, 5}) {
            auto config = n_sides_setup(2, true, 3); config.networked_transport = true;
            auto record = conflict(config, 3, true); campaign_accounts(record);
            auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
            check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
            (void)take(game.step(executor));
            const auto deadline = game.galaxy().seat_control()->battle->deadline_tick;
            const auto join_tick = static_cast<std::uint64_t>(static_cast<std::int64_t>(deadline) + offset);
            expect(game.galaxy().seat_control()->battle->resolved && game.completed_tick() <= join_tick,
                "the room opens its window before the join tick");
            while (game.completed_tick() < join_tick) (void)take(game.step(executor));
            expect(game.completed_tick() == join_tick, "the join is submitted for exactly its lockstep tick");
            const auto row_of = [&] { return game.galaxy().seat_control()->battle->joins.front().side; };
            const auto last_reason = [&] { return game.galaxy().snapshot()->events().front().reason; };
            check(game.submit({{join_tick, {2}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
            (void)take(game.step(executor));
            const bool accepted = offset < 0;
            expect(accepted ? row_of() == Side::second && game.galaxy().seat_control()->battle->ready.size() == 2
                            : row_of() == Side::stay_out && game.galaxy().seat_control()->battle->ready.size() == 1
                                && last_reason() == galactic::GalacticRejectReason::not_authorized,
                accepted ? "a join the tick before the deadline is accepted and the joiner is a readiness participant"
                         : "a join at or after the deadline tick is refused with not_authorized and changes nothing");
            if (!accepted) {
                // The seat keeps its stay_out / spectate switch after the deadline, until the battle starts.
                for (const auto choice : {Side::spectate, Side::stay_out, Side::spectate}) {
                    check(game.submit({{game.completed_tick(), {2}, 2 + static_cast<std::uint32_t>(choice)}, galactic::JoinBattleSide{record.id, choice}}));
                    (void)take(game.step(executor));
                    expect(row_of() == choice, "stay_out and spectate still switch after the deadline");
                }
                check(game.submit({{game.completed_tick(), {2}, 9}, galactic::JoinBattleSide{record.id, Side::first}}));
                (void)take(game.step(executor));
                expect(row_of() == Side::spectate && last_reason() == galactic::GalacticRejectReason::not_authorized,
                    "a later fighting join is refused too and the spectate choice stays");
            }
            const auto hash = game.state_sha256();
            const auto key = std::to_string(offset);
            if (workers == 1) reference[key] = hash; else expect(hash == reference[key], "the join window replays to the same hash on 1/2/4/8 workers");
        }
    }
}
// Owner 12-08 (#9966): the fighters load first and the battle runs; a bystander that made no choice before the timeout (it stays
// out by default) may still press Spectate, and back, at ANY time while the battle runs. Every press is the agreed join command by
// its lockstep tick, the same on every peer; a fighting join stays refused for the whole battle.
void spectate_during_the_battle_after_the_timeout() {
    using Side = galactic::BattleJoinSide;
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = n_sides_setup(2, true, 3); config.networked_transport = true;
        auto record = conflict(config, 3, true); campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        const auto deadline = game.galaxy().seat_control()->battle->deadline_tick;
        const auto row_of = [&] { return game.galaxy().seat_control()->battle->joins.front().side; };
        const auto last_reason = [&] { return game.galaxy().snapshot()->events().front().reason; };
        // The fighter loads first: its report starts the battle, and the bystander (seat 2) has chosen nothing.
        check(game.submit({{game.completed_tick(), {1}, 1}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready_resolved && game.battle()->completed_tick() >= 1 && row_of() == Side::stay_out,
            "the fighters' reports start the battle while the bystander still has made no choice");
        while (game.completed_tick() < deadline + 3) (void)take(game.step(executor));
        expect(game.battle()->completed_tick() >= 1, "the battle still runs after the side-choice timeout");
        std::uint32_t sequence = 0;
        for (const auto side : {Side::first, Side::second}) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
            expect(row_of() == Side::stay_out && last_reason() == galactic::GalacticRejectReason::not_authorized,
                "a fighting join is refused while the battle runs");
        }
        for (const auto side : {Side::spectate, Side::stay_out, Side::spectate}) {
            check(game.submit({{game.completed_tick(), {2}, ++sequence}, galactic::JoinBattleSide{record.id, side}}));
            (void)take(game.step(executor));
            expect(row_of() == side, "the bystander switches stay_out <-> spectate during the battle");
        }
        roundtrip(game, executor);
        expect(row_of() == Side::spectate, "the late choice survives a checkpoint");
        for (int i = 0; i < 3; ++i) (void)take(game.step(executor));
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash; else expect(hash == reference, "the late spectator replays to the same hash on 1/2/4/8 workers");
    }
}
// #8449 (project policy, no retail counterpart): in a multiplayer room (votes configured) a battle with two or more active human
// seats stays at tick zero until every active human fighter has reported its battle view loaded (BattleViewReady) or the agreed
// deadline has passed. A seat that stays out or leaves does not hold the others.
void battle_ready_gate() {
    using Side = galactic::BattleJoinSide;
    // The command's replay bytes.
    const galactic::CommandPayload report = galactic::BattleViewReady{11};
    auto wire = galactic::encode_payload(report);
    expect(galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_view_ready, wire) == report,
        "the readiness report has canonical replay bytes");
    wire.push_back(1);
    expect(!galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_view_ready, wire), "extra bytes are refused");
    expect(!galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::battle_view_ready,
        galactic::encode_payload(galactic::BattleViewReady{0})), "a report names a conflict");
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        // Two human sides fight each other (seats 1 and 2): no join, only the gate.
        auto config = n_sides_setup(2, true); config.networked_transport = true;
        const auto record = conflict(config, 2);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        const auto opened = *game.galaxy().seat_control()->battle;
        expect(opened.resolved && opened.joins.empty() && !opened.ready_resolved && opened.ready.size() == 2
            && opened.ready_deadline_tick - opened.started_tick == galactic::battle_ready_timeout_ticks
            && opened.ready.front() == galactic::BattleReady{{1}, false} && opened.ready.back() == galactic::BattleReady{{2}, false},
            "two human fighters: one open readiness row each and the 10 minute project deadline");
        for (int i = 0; i < 5; ++i) (void)take(game.step(executor));
        expect(game.battle()->completed_tick() == 0 && game.galaxy().seat_control()->battle->ready_resolved == false, "the child waits at tick zero");
        check(game.submit({{game.completed_tick(), {1}, 1}, galactic::BattleViewReady{record.id + 1}}));
        (void)take(game.step(executor));
        expect(game.galaxy().snapshot()->events().front().reason == galactic::GalacticRejectReason::unknown_subject
            && !game.galaxy().seat_control()->battle->ready.front().ready, "a stale conflict id reports nothing");
        check(game.submit({{game.completed_tick(), {1}, 2}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready.front().ready && game.battle()->completed_tick() == 0, "one seat ready does not start the battle");
        check(game.submit({{game.completed_tick(), {1}, 3}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.galaxy().snapshot()->events().front().reason == galactic::GalacticRejectReason::not_authorized, "a seat reports once");
        check(game.submit({{game.completed_tick(), {3}, 1}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(!game.galaxy().seat_control()->battle->ready_resolved, "a seat without a row decides nothing");
        roundtrip(game, executor);
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready_resolved && game.battle()->completed_tick() >= 1,
            "the last report starts the battle on the same tick on every peer");
        const auto hash = game.state_sha256();
        if (workers == 1) reference = hash; else expect(hash == reference, "the gate releases identically on 1/2/4/8 workers");
    }
    {   // A battle against the AI with one uninvolved human seat (#9635): it stays out at once, and a side it joins afterwards joins the gate.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true, 3); config.networked_transport = true;
        auto record = conflict(config, 3, true); campaign_accounts(record);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->resolved && game.galaxy().seat_control()->battle->ready.size() == 1
            && game.galaxy().seat_control()->battle->joins.front() == galactic::BattleJoin{{2}, Side::stay_out}, "the gate is open and the uninvolved seat already stays out");
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::JoinBattleSide{record.id, Side::second}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready.size() == 2 && game.battle()->completed_tick() == 0,
            "a seat that joins a side becomes a readiness participant and the child still loads");
        for (const std::uint32_t seat : {1U, 2U}) check(game.submit({{game.completed_tick(), {seat}, 2}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.battle()->completed_tick() >= 1, "both views loaded: the battle starts");
    }
    {   // Both fighting factions are AI (#9635): no fighter's view to wait for, so the uninvolved humans keep their choice (stay out
        // by default, spectate on press) until the join countdown, which is when the battle started before.
        const eawr::sim::InlineExecutor executor;
        auto world = take(galactic::GalacticSession::create(setup()));
        check(world.begin_battle_roles(42, 3, 4, 0, 100, 1000));
        expect(world.seat_control()->battle->ready.empty(), "AI-only battle starts with no human fighters");
        expect(world.seat_control()->battle->resolved && !world.resolve_battle_roles(100, Side::stay_out), "uninvolved humans stay out from the start; no deadline decides");
        expect(world.battle_ready_pending() && !world.resolve_battle_ready(1) && !world.resolve_battle_ready(99),
            "the window stays open for the bystanders until the join countdown");
        const auto rows = world.seat_control()->battle->joins;
        expect(rows.size() >= 2, "several humans are uninvolved in an AI-only battle");
        check(world.submit({{world.completed_tick(), rows.front().seat, 1}, galactic::JoinBattleSide{42, Side::spectate}}));
        (void)take(world.step(executor));
        expect(world.seat_control()->battle->joins.front().side == Side::spectate && !world.resolve_battle_ready(99),
            "one spectator is not every bystander: the countdown still holds");
        for (std::size_t index = 1; index < rows.size(); ++index)
            check(world.submit({{world.completed_tick(), rows[index].seat, 1}, galactic::JoinBattleSide{42, Side::spectate}}));
        (void)take(world.step(executor));
        expect(world.resolve_battle_ready(99), "every bystander chose to watch: nothing is left to wait for");
        expect(world.seat_control()->battle->ready.empty() && world.seat_control()->battle->ready_resolved,
            "AI-only battle requires no view reports");
    }
    {   // The countdown starts an AI-only battle whose bystanders all stay out.
        auto world = take(galactic::GalacticSession::create(setup()));
        check(world.begin_battle_roles(42, 3, 4, 0, 100, 1000));
        expect(world.battle_ready_pending() && !world.resolve_battle_ready(99) && world.resolve_battle_ready(100),
            "the join countdown ends the window of an AI-only battle");
    }
    {   // The deadline starts the battle without the seats that never reported.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true); config.networked_transport = true;
        const auto record = conflict(config, 2);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        const auto deadline = game.galaxy().seat_control()->battle->ready_deadline_tick;
        std::uint64_t guard{};
        while (!game.galaxy().seat_control()->battle->ready_resolved && ++guard < deadline + 10) {
            expect(game.battle()->completed_tick() == 0, "the child waits for the readiness report");
            (void)take(game.step(executor));
        }
        expect(game.galaxy().seat_control()->battle->ready_resolved && game.completed_tick() == deadline + 1, "the deadline decides on the agreed tick");
        (void)take(game.step(executor));
        expect(game.battle()->completed_tick() >= 1, "the battle then starts without the seats that never reported");
    }
    {   // A seat that left does not hold the others.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true); config.networked_transport = true;
        const auto record = conflict(config, 2);
        auto game = take(campaign::GameSession::create(config)); check(game.configure_multiplayer_votes(30));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::SeatLeave{}}));
        (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), {1}, 1}, galactic::BattleViewReady{record.id}}));
        (void)take(game.step(executor));
        expect(game.galaxy().seat_control()->battle->ready_resolved, "the remaining seat's report is enough once the other seat left");
    }
    {   // No votes configured (not a multiplayer room): no gate, the battle starts as before.
        const eawr::sim::InlineExecutor executor;
        auto config = n_sides_setup(2, true);
        const auto record = conflict(config, 2);
        auto game = take(campaign::GameSession::create(config));
        check(game.stage_battle(record, content(record), eawr::campaign::ScriptRequirement::none));
        for (int i = 0; i < 5; ++i) (void)take(game.step(executor));
        expect(!game.galaxy().seat_control()->battle, "a room without votes opens no readiness gate");
        expect(game.battle()->completed_tick() >= 1, "and its battle starts as before");
    }
}
} // namespace
int case_galactic_seat_roles_tests() {
    std::string running;
    try {
        running = "seeded_controller_ties"; seeded_controller_ties();
        running = "campaign_battle_debug_permission"; campaign_battle_debug_permission();
        running = "cooperative_no_human_and_solo"; cooperative_no_human_and_solo();
        running = "cooperative_cross_path_corpus"; cooperative_cross_path_corpus();
        running = "cooperative_departure_continuation"; cooperative_departure_continuation();
        running = "cooperative_departure_lockstep"; cooperative_departure_lockstep();
        running = "joiner_departure_mid_battle"; joiner_departure_mid_battle();
        running = "controller_provenance"; controller_provenance();
        running = "roster_and_dropout"; roster_and_dropout();
        running = "human_side_caps"; human_side_caps();
        running = "join_choice_and_checkpoint"; join_choice_and_checkpoint(); watching_seats_keep_their_choice_over_a_rejoin();
        running = "uninvolved_seat_stays_out_at_once"; uninvolved_seat_stays_out_at_once();
        running = "no_gate_window_closes_at_the_tactical_start"; no_gate_window_closes_at_the_tactical_start();
        running = "stay_out_choice"; stay_out_choice();
        running = "stay_out_clock_admission"; stay_out_clock_admission();
        running = "stay_out_treasury_belongs_to_the_battle"; stay_out_treasury_belongs_to_the_battle();
        running = "stay_out_orders_during_battle"; stay_out_orders_during_battle();
        running = "stay_out_coop_partners_share_orders"; stay_out_coop_partners_share_orders();
        running = "joiners_enable_the_split"; joiners_enable_the_split();
        running = "single_joiner_takes_the_ai_side"; single_joiner_takes_the_ai_side();
        running = "join_leave_and_return_with_policy"; join_leave_and_return_with_policy();
        running = "join_three_peers_lockstep"; join_three_peers_lockstep();
        running = "many_human_sides_lockstep"; many_human_sides_lockstep();
        running = "joiner_retreat_rule"; joiner_retreat_rule();
        running = "battle_start_events"; battle_start_events();
        running = "unrelated_ai_activity"; unrelated_ai_activity();
        running = "battle_refuses_a_new_seat"; battle_refuses_a_new_seat();
        running = "readiness_departure_and_return"; readiness_departure_and_return();
        running = "all_peers_lockstep"; all_peers_lockstep();
        running = "generated_controller_orders"; generated_controller_orders();
        running = "rejoin_ends_fast_forward"; rejoin_ends_fast_forward();
        running = "stay_out_default_and_toggle"; stay_out_default_and_toggle();
        running = "late_join_refused_after_deadline"; late_join_refused_after_deadline();
        running = "spectate_during_the_battle_after_the_timeout"; spectate_during_the_battle_after_the_timeout();
        running = "battle_ready_gate"; battle_ready_gate();
        running = "readiness_window_checkpoint"; readiness_window_checkpoint();
        running = "malformed_battle_roles_restore"; malformed_battle_roles_restore();
    }
    catch (const std::exception& error) { std::cerr << running << ": " << error.what() << '\n'; return 1; }
    return failures == 0 ? 0 : 1;
}
