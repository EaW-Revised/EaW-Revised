#include "galactic_support.hpp"
#include "ability_fixture.hpp"

#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include <type_traits>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The command envelope and the galactic replay EAWRGCR v3 (ADR-015, ADR-020,
// docs/galactic-replay-format.md): byte round trip, every refusal diagnostic, out-of-order and
// late submission, and a live run that replays itself headless with identical per-tick hashes.
namespace {

using namespace galactic_test;
using galactic::GalacticReplay;
using galactic::GalacticSession;
namespace codes = galactic::diagnostic_codes;

using Bytes = std::vector<std::uint8_t>;

// Keep every declared galactic opcode here; reservation range bounds are not opcodes.
constexpr std::array galactic_command_opcodes{
    galactic::galactic_opcodes::create_fleet,
    galactic::galactic_opcodes::add_members,
    galactic::galactic_opcodes::remove_members,
    galactic::galactic_opcodes::merge_fleets,
    galactic::galactic_opcodes::move_fleet,
    galactic::galactic_opcodes::set_orbit_slot,
    galactic::galactic_opcodes::production,
    galactic::galactic_opcodes::land_transports,
    galactic::galactic_opcodes::buy,
    galactic::galactic_opcodes::observer_intelligence,
    galactic::galactic_opcodes::black_market_prepare,
    galactic::galactic_opcodes::black_market_buy,
    galactic::galactic_opcodes::special_prepare,
    galactic::galactic_opcodes::special_execute,
    galactic::galactic_opcodes::special_cancel,
    galactic::galactic_opcodes::ability,
    galactic::galactic_opcodes::launch_from_surface,
    galactic::galactic_opcodes::launch_fleet,
    galactic::galactic_opcodes::recheck_orbit,
};
static_assert([] {
    for (std::size_t i = 0; i < galactic_command_opcodes.size(); ++i)
        for (std::size_t j = i + 1; j < galactic_command_opcodes.size(); ++j)
            if (galactic_command_opcodes[i] == galactic_command_opcodes[j]) return false;
    return true;
}(), "galactic command opcodes must be unique");

static_assert(std::is_same_v<galactic::SeatId, eawr::sim::SeatId>);
static_assert(std::is_same_v<decltype(eawr::checkpoint::Seat{}.seat_id), eawr::sim::SeatId>);
static_assert(std::is_same_v<decltype(eawr::sim::tactical::SeatBinding{}.seat), galactic::SeatId>);
static_assert(std::is_same_v<galactic::SeatKind, eawr::checkpoint::SeatKind>);
static_assert(!std::is_convertible_v<galactic::PlayerId, galactic::SeatId>);
static_assert(!std::is_convertible_v<galactic::SeatId, galactic::PlayerId>);

[[nodiscard]] bool parse_fails(const Bytes& bytes, const std::string_view code) {
    const auto parsed = galactic::parse_replay(bytes, "test.eawr-gcreplay");
    return !parsed && parsed.error().code == code && parsed.error().logical_path == std::string("test.eawr-gcreplay");
}

// A live run: each tick's commands are submitted just before that tick steps, in seat-reversed
// order, as a game would receive them. Returns the per-tick hashes and the session's record().
[[nodiscard]] std::pair<std::vector<std::string>, GalacticReplay> live(
    const galactic::GalacticSetup& setup, const eawr::sim::PartitionExecutor& executor, const std::uint64_t ticks) {
    auto session = GalacticSession::create(setup).value();
    const auto commands = script(setup, ticks);
    std::vector<std::string> hashes;
    std::size_t next = 0;
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        std::vector<galactic::GameCommand> batch;
        while (next < commands.size() && commands[next].key.tick == tick) batch.push_back(commands[next++]);
        std::stable_sort(batch.begin(), batch.end(), [](const galactic::GameCommand& left, const galactic::GameCommand& right) {
            return left.key.seat > right.key.seat;
        });
        for (const auto& command : batch) expect(static_cast<bool>(session.submit(command)), "live command admitted");
        hashes.push_back(session.step(executor).value().state_hash.get());
    }
    return {hashes, session.record()};
}

[[nodiscard]] std::vector<std::string> replayed(const GalacticReplay& replay, const eawr::sim::PartitionExecutor& executor) {
    auto created = GalacticSession::from_replay(replay);
    expect(static_cast<bool>(created), "the recorded replay creates a session");
    if (!created) return {};
    auto session = std::move(created).value();
    std::vector<std::string> hashes;
    while (session.completed_tick() < replay.final_tick_count) hashes.push_back(session.step(executor).value().state_hash.get());
    return hashes;
}

void live_equals_replay() {
    galactic::SyntheticGalaxyOptions options;
    options.planets = 40;
    options.players = 3;
    options.coop_seat = true;
    const auto setup = galactic::synthetic_galaxy(options);
    const eawr::sim::InlineExecutor inline_executor;
    const auto [hashes, record] = live(setup, inline_executor, 60);
    expect(record.final_tick_count == 60 && record.setup == setup, "record() holds the setup and the final tick");
    expect(record.commands == script(setup, 60), "record() holds every executed command in canonical order");
    const auto written = galactic::write_replay(record);
    expect(static_cast<bool>(written), "the record writes");
    if (!written) return;
    const auto parsed = galactic::parse_replay(written.value());
    expect(parsed && parsed.value() == record, "the replay parses back to the record");
    const auto rewritten = parsed ? galactic::write_replay(parsed.value()) : written;
    expect(rewritten && rewritten.value() == written.value(), "write(parse(bytes)) == bytes");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        expect(replayed(parsed.value(), pool) == hashes,
            "the headless replay on " + std::to_string(workers) + " workers reproduces the live per-tick hashes");
    }
}

void ability_respawn_default_round_trip() {
    for (const auto seconds : {-1, 0, 1}) {
        auto setup = ability_fixture::base_setup();
        setup.ability_host->default_hero_absence = ability_fixture::whole(seconds);
        const GalacticReplay replay{setup, 0, {}};
        const auto bytes = galactic::write_replay(replay);
        expect(static_cast<bool>(bytes), "ability setup with authored default writes");
        if (!bytes) continue;
        const auto parsed = galactic::parse_replay(bytes.value());
        expect(parsed && parsed.value() == replay, "ability setup preserves negative, zero and positive respawn defaults");
    }
}

void human_side_round_trip() {
    struct HumanShape { std::uint32_t count; std::uint32_t first_side; };
    for (const auto shape : {HumanShape{8, 8}, HumanShape{8, 4}, HumanShape{4, 1}}) {
        galactic::SyntheticGalaxyOptions options;
        options.players = 4;
        auto setup = galactic::synthetic_galaxy(options);
        setup.seats.clear();
        for (std::uint32_t id = 1; id <= shape.count; ++id) {
            setup.seats.push_back({{id}, id % 2 + 1, galactic::SeatKind::human, id - 1, true,
                id <= shape.first_side ? 1U : 2U});
        }
        setup.seats.push_back({{shape.count + 1}, 3, galactic::SeatKind::ai, shape.count, true, 0});
        setup.seats.push_back({{shape.count + 2}, 4, galactic::SeatKind::script, shape.count + 1, true, 0});
        const GalacticReplay record{setup, 1, {}};
        const auto written = galactic::write_replay(record);
        expect(static_cast<bool>(written), "coop 8v-AI / versus 4v4 / versus 1v3 replay writes");
        if (!written) continue;
        const auto parsed = galactic::parse_replay(written.value());
        expect(parsed && parsed.value() == record && static_cast<bool>(GalacticSession::from_replay(parsed.value())),
            "replay preserves human-side membership independently of ownership");
        const std::size_t first_seat = 96 + 4 + setup.players.size() * 12 + 4;
        const Bytes first_row{1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0};
        expect(std::equal(first_row.begin(), first_row.end(), written.value().begin()
                + static_cast<std::ptrdiff_t>(first_seat)),
            "shared seat types preserve the replay v1 18-byte row");
        auto third_side = written.value();
        third_side[first_seat + (shape.count - 1) * 18 + 14] = 3;
        third_side[first_seat + (shape.count - 2) * 18 + 14] = 2;
        // #8071: a third explicit human side is a valid setup now (one faction per side is the seat policy's rule).
        auto three_sides = record;
        three_sides.setup.seats[shape.count - 1].human_side_id = 3;
        three_sides.setup.seats[shape.count - 2].human_side_id = 2;
        const auto reparsed = galactic::parse_replay(third_side);
        expect(reparsed && reparsed.value() == three_sides, "a third explicit human side parses on load");
        if (reparsed) {
            const auto rewritten = galactic::write_replay(reparsed.value());
            expect(rewritten && rewritten.value() == third_side, "a third explicit human side round trips byte for byte");
        }
        if (shape.count == 8) {
            auto ninth_human = written.value();
            ninth_human[first_seat + 8 * 18 + 8] = static_cast<std::uint8_t>(galactic::SeatKind::human);
            ninth_human[first_seat + 8 * 18 + 14] = 1;
            expect(parse_fails(ninth_human, codes::invalid_setup), "a ninth human is refused on load");
        }
    }
}

// Eight human versus sides, one faction each, and one AI faction: the largest versus roster (#8071).
void eight_human_sides_round_trip() {
    const auto setup = galactic::synthetic_galaxy({.players = galactic::galactic_max_human_sides + 1, .human_sides = galactic::galactic_max_human_sides});
    std::set<galactic::HumanSideId> sides;
    for (const auto& seat : setup.seats) if (seat.kind == galactic::SeatKind::human) sides.insert(seat.human_side_id);
    expect(sides.size() == galactic::galactic_max_human_sides, "the synthetic galaxy seats the cap's worth of human sides");
    const GalacticReplay record{setup, 1, {}};
    const auto written = galactic::write_replay(record);
    expect(static_cast<bool>(written), "an eight-side replay writes");
    if (!written) return;
    const auto parsed = galactic::parse_replay(written.value());
    expect(parsed && parsed.value() == record && static_cast<bool>(GalacticSession::from_replay(parsed.value())),
        "an eight-side replay round trips and starts a session");
}

void submission_order() {
    const auto setup = galactic::synthetic_galaxy();
    const eawr::sim::InlineExecutor executor;
    auto canonical = GalacticSession::create(setup).value();
    auto reversed = GalacticSession::create(setup).value();
    const auto commands = script(setup, 20);
    for (const auto& command : commands) expect(static_cast<bool>(canonical.submit(command)), "canonical submit");
    // Out of order across seats and ticks: per seat it still follows (tick, sequence).
    auto shuffled = commands;
    std::stable_sort(shuffled.begin(), shuffled.end(), [](const galactic::GameCommand& left, const galactic::GameCommand& right) {
        return left.key.seat > right.key.seat;
    });
    for (const auto& command : shuffled) expect(static_cast<bool>(reversed.submit(command)), "shuffled submit");
    for (int tick = 0; tick < 20; ++tick) {
        expect(canonical.step(executor).value().state_sha256 == reversed.step(executor).value().state_sha256,
            "submission order across seats never changes a hash");
    }
    expect(canonical.record() == reversed.record(), "and both record the same replay");
    expect(has_code(canonical.submit(owner(5, {1}, 1000, setup.planets[0].id, 2)), codes::late_command),
        "a late command is refused");
}

void raid_codec() {
    using namespace galactic;
    for (const bool raid : {false, true}) for (const auto slot : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{std::uint8_t{2}}}) {
        const CommandPayload order = MoveFleet{10, {1, 2}, slot, raid};
        auto bytes = encode_payload(order);
        expect(layer_of(order) == CommandLayer::galactic && opcode_of(order) == 5, "raid keeps MoveFleet opcode 5");
        expect(bytes.size() == 38 + (slot ? 1U : 0U) && bytes[bytes.size() - 9] == (raid ? 1 : 0), "raid is a mandatory canonical boolean before the destination identity");
        expect(decode_payload(CommandLayer::galactic, 5, bytes) == order, "ordinary and raid moves round-trip with either slot form");
        bytes[bytes.size() - 9] = 2;
        expect(!decode_payload(CommandLayer::galactic, 5, bytes), "non-boolean raid is refused");
        bytes.pop_back();
        expect(!decode_payload(CommandLayer::galactic, 5, bytes), "old move bytes are refused");
        auto setup = synthetic_galaxy();
        GalacticReplay replay{setup, 1, {{{0, {1}, 1}, order}}};
        const auto written = write_replay(replay);
        expect(written && parse_replay(written.value()).value() == replay, "raid bit survives replay bytes");
    }
    expect(!MoveFleet{}.raid, "ordinary producers default to nonraid");
}

void payloads() {
    using galactic::CommandLayer;
    const galactic::CommandPayload set_owner = galactic::DebugSetPlanetOwner{3, 2};
    const galactic::CommandPayload set_orbit = galactic::DebugSetFleetOrbit{20, 4};
    const galactic::CommandPayload tactical = galactic::TacticalLayerCommand{99, 3, {1, 2, 3}};
    const galactic::CommandPayload leave = galactic::SeatLeave{};
    const galactic::CommandPayload rejoin = galactic::SeatRejoin{};
    const galactic::CommandPayload role = galactic::JoinBattleSide{99, galactic::BattleJoinSide::second};
    galactic::SetAutoResolve change;
    change.selection.difficulty_modifiers = false;
    const galactic::CommandPayload rule = change;
    auto payload = galactic::encode_payload(rule);
    expect(galactic::opcode_of(rule) == 23 && galactic::layer_of(rule) == CommandLayer::session
        && galactic::decode_payload(CommandLayer::session, 23, payload) == rule, "solo solver change round trips");
    payload.back() = 2;
    expect(!galactic::decode_payload(CommandLayer::session, 23, payload), "invalid difficulty flag refused");
    payload.pop_back();
    expect(!galactic::decode_payload(CommandLayer::session, 23, payload), "missing difficulty flag refused");
    const galactic::CommandPayload retreat = galactic::PendingBattleRetreat{99};
    expect(galactic::layer_of(retreat) == CommandLayer::session
            && galactic::opcode_of(retreat) == galactic::session_opcodes::pending_battle_retreat
            && galactic::decode_payload(CommandLayer::session, galactic::opcode_of(retreat), galactic::encode_payload(retreat)) == retreat,
        "pending battle retreat round trips as a session command");
    auto invalid_retreat = galactic::encode_payload(retreat);
    invalid_retreat.push_back(0);
    expect(!galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::pending_battle_retreat, invalid_retreat),
        "pending battle retreat rejects trailing bytes");
    expect(!galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::pending_battle_retreat,
        galactic::encode_payload(galactic::PendingBattleRetreat{})), "pending battle retreat rejects a zero conflict");
    // Stay on the galaxy rides the same session opcode (14) as a side: its wire byte is the enum value, no format change.
    const galactic::CommandPayload stay = galactic::JoinBattleSide{99, galactic::BattleJoinSide::stay_out};
    expect(galactic::layer_of(stay) == CommandLayer::session && galactic::opcode_of(stay) == galactic::session_opcodes::battle_join_side
            && galactic::opcode_of(stay) == 14 && galactic::encode_payload(stay).size() == 9 && galactic::encode_payload(stay).back() == 3,
        "stay on the galaxy is the join command (opcode 14) with side byte 3");
    {
        auto setup = galactic::synthetic_galaxy();
        const galactic::GalacticReplay replay{setup, 1, {{{0, {1}, 1}, stay}, {{0, {2}, 1}, role}}};
        const auto written = galactic::write_replay(replay);
        expect(written && galactic::parse_replay(written.value()).value() == replay,
            "a journaled stay-out choice survives replay bytes next to a side choice");
    }
    expect(galactic::layer_of(set_owner) == CommandLayer::session && galactic::opcode_of(set_owner) == 62,
        "debug set-owner is session opcode 62");
    expect(galactic::layer_of(set_orbit) == CommandLayer::session && galactic::opcode_of(set_orbit) == 63,
        "debug set-orbit is session opcode 63");
    expect(galactic::layer_of(tactical) == CommandLayer::tactical && galactic::opcode_of(tactical) == 3,
        "a tactical command keeps its tactical opcode");
    for (const auto& payload : {set_owner, set_orbit, tactical, leave, rejoin, role, stay}) {
        const auto bytes = galactic::encode_payload(payload);
        expect(galactic::decode_payload(galactic::layer_of(payload), galactic::opcode_of(payload), bytes) == payload,
            "a payload decodes from its bytes");
    }
    expect(galactic::encode_payload(set_owner).size() == 12 && galactic::encode_payload(set_orbit).size() == 16,
        "payload sizes as documented");
    auto longer = galactic::encode_payload(set_owner);
    longer.push_back(0);
    expect(!galactic::decode_payload(CommandLayer::session, 62, longer), "a payload with trailing bytes is refused");
    expect(galactic::decode_payload(CommandLayer::session, 1, {}) == galactic::CommandPayload{galactic::PauseGalaxy{}}
            && galactic::decode_payload(CommandLayer::session, 2, {}) == galactic::CommandPayload{galactic::ResumeGalaxy{}},
        "pause and resume are session opcodes 1 and 2 with empty payloads");
    expect(!galactic::decode_payload(CommandLayer::session, 1, Bytes(1, 0)), "a pause with a payload is refused");
    expect(galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::seat_leave, {}) == leave
            && galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::seat_rejoin, {}) == rejoin,
        "leave and rejoin use their assigned opcodes with empty payloads");
    expect(!galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::seat_leave, Bytes(1, 0))
            && !galactic::decode_payload(CommandLayer::session, galactic::session_opcodes::seat_rejoin, Bytes(1, 0)),
        "leave and rejoin reject trailing payload bytes");
    for (std::uint16_t opcode = 5; opcode <= 61; ++opcode) {
        if (opcode == galactic::session_opcodes::seat_leave || opcode == galactic::session_opcodes::seat_rejoin) continue;
        expect(!galactic::decode_payload(CommandLayer::session, opcode, {}), "other session opcodes 5..61 refuse empty payloads");
    }
    for (std::uint16_t opcode = 1; opcode <= 127; ++opcode) {
        expect(!galactic::decode_payload(CommandLayer::galactic, opcode, Bytes(16, 0)), "galactic opcodes are reserved only");
    }
    expect(!galactic::decode_payload(CommandLayer::tactical, 0, Bytes(8, 0)) && !galactic::decode_payload(CommandLayer::tactical, 256, Bytes(8, 0))
            && !galactic::decode_payload(CommandLayer::tactical, 3, Bytes(7, 0)),
        "a tactical command needs a tactical opcode and a conflict");
    expect(galactic::tactical_retreat_opcode == 28, "the tactical retreat keeps its reserved opcode");
}

void refusals() {
    const auto setup = galactic::synthetic_galaxy();
    GalacticReplay replay{setup, 10, {}};
    replay.commands.push_back(owner(1, {1}, 1, setup.planets[0].id, 2));
    replay.commands.push_back(orbit(1, {2}, 1, setup.fleets[2].id, setup.planets[3].id));
    replay.commands.push_back(owner(4, {1}, 2, setup.planets[1].id, 1));
    const auto good = galactic::write_replay(replay).value();

    // Every strict prefix is refused without a crash; the full bytes parse.
    for (std::size_t size = 0; size < good.size(); ++size) {
        const auto parsed = galactic::parse_replay(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)));
        expect(!parsed, "a truncated replay (" + std::to_string(size) + " bytes) is refused");
    }
    expect(static_cast<bool>(galactic::parse_replay(good)), "the whole replay parses");

    const auto patched = [&](const std::size_t offset, const std::uint8_t value) {
        auto bytes = good;
        bytes[offset] = value;
        return bytes;
    };
    auto trailing = good;
    trailing.push_back(0);
    expect(parse_fails(trailing, codes::replay_malformed), "trailing bytes: EAWR-SIM-0510");
    expect(parse_fails(patched(0, 'X'), codes::replay_malformed), "bad magic: EAWR-SIM-0510");
    const auto old_ready_gate_identity = galactic::parse_replay(patched(8, 15));
    expect(!old_ready_gate_identity && old_ready_gate_identity.error().code == codes::replay_version
            && old_ready_gate_identity.error().message == "unsupported galactic replay version 15",
        "pre-ready-gate replay is refused with its format version");
    expect(parse_fails(patched(8, 1), codes::replay_version), "old format version: EAWR-SIM-0511");
    expect(parse_fails(patched(8, galactic::galactic_replay_format_version + 1), codes::replay_version),
        "unknown format version: EAWR-SIM-0511");
    expect(parse_fails(patched(12, 9), codes::replay_version), "another rules version: EAWR-SIM-0511");
    // Bits 0 to 7 of the 16 header flags have a meaning; every other one is refused. A new flag moves this bound.
    for (unsigned bit = 8; bit < 16; ++bit)
        expect(parse_fails(patched(10 + bit / 8, static_cast<std::uint8_t>(1U << (bit % 8))), codes::replay_malformed),
            "unknown header flag bit " + std::to_string(bit) + ": EAWR-SIM-0510");
    expect(parse_fails(patched(10, 8), codes::replay_malformed), "networked bit without explicit transport is refused");
    for (const bool networked : {false, true}) {
        auto choice = replay; choice.setup.networked_transport = networked;
        const auto bytes = galactic::write_replay(choice).value();
        const auto parsed = galactic::parse_replay(bytes).value();
        expect(parsed.setup.networked_transport == networked
            && parsed.setup.uses_network_transport() == networked,
            "both explicit local and networked transports survive the replay codec");
        expect(galactic::write_replay(parsed).value() == bytes, "transport replay is byte canonical");
    }
    {   // DEV-43: the room's retreat rule is header flag bit 4 (16). Absent is off, so every replay and save made without it is
        // byte-identical to before; on survives the codec and the canonical re-encode.
        auto without = replay; without.setup.pending_retreat_allowed = false;
        auto with = replay; with.setup.pending_retreat_allowed = true;
        const auto plain = galactic::write_replay(without).value();
        const auto flagged = galactic::write_replay(with).value();
        expect(plain == good, "a replay without the rule is the bytes it always was");
        std::size_t differing = 0;
        for (std::size_t i = 0; i < plain.size() && plain.size() == flagged.size(); ++i) differing += plain[i] != flagged[i] ? 1U : 0U;
        expect(plain.size() == flagged.size() && differing == 1 && flagged[10] == (plain[10] | 16), "the rule is one header flag bit and no other byte");
        const auto parsed = galactic::parse_replay(flagged).value();
        expect(parsed.setup.pending_retreat_allowed && !galactic::parse_replay(plain).value().setup.pending_retreat_allowed,
            "the rule survives the replay codec; an absent flag is off");
        expect(galactic::write_replay(parsed).value() == flagged, "a replay with the rule is byte canonical");
    }
    {   // WST-D1: header flag bit 5 (32), absent is off.
        auto with = replay; with.setup.untagged_story_events = true;
        const auto flagged = galactic::write_replay(with).value();
        expect(flagged.size() == good.size() && flagged[10] == (good[10] | 32), "the story-event rule is one header flag bit");
        const auto parsed = galactic::parse_replay(flagged).value();
        expect(parsed.setup.untagged_story_events && !galactic::parse_replay(good).value().setup.untagged_story_events,
            "the story-event rule survives the replay codec; an absent flag is off");
        expect(galactic::write_replay(parsed).value() == flagged, "a replay with the story-event rule is byte canonical");
    }
    {   // Fleet parking in space battles: header flag bit 6 (64), absent is off.
        auto with = replay; with.setup.space_fleet_grouping = true;
        const auto flagged = galactic::write_replay(with).value();
        expect(flagged.size() == good.size() && flagged[10] == (good[10] | 64), "the fleet grouping rule is one header flag bit");
        const auto parsed = galactic::parse_replay(flagged).value();
        expect(parsed.setup.space_fleet_grouping && !galactic::parse_replay(good).value().setup.space_fleet_grouping,
            "the fleet grouping rule survives the replay codec; an absent flag is off");
        expect(galactic::write_replay(parsed).value() == flagged, "a replay with the fleet grouping rule is byte canonical");
    }
    {   // #13296: who wrote the journal's entries, tag 19. Without a mark the tag is absent.
        using Runs = std::vector<galactic::NativeAuthorRun>;
        using Writer = galactic::NativeWriter;
        auto plain = replay;
        for (std::uint64_t i = 1; i <= 6; ++i)
            plain.native_effects.push_back({i / 3, i, galactic::NativeEffectPhase::barrier, galactic::NativeEffectKind::cash, {7}});
        auto marked = plain;
        marked.native_authors = {{1, 2, {Writer::ai, 0}}, {3, 1, {Writer::script, 1}}, {5, 1, {Writer::script, 1}}, {6, 1, {Writer::story, 0}}};
        const auto without = galactic::write_replay(plain).value(), with = galactic::write_replay(marked).value();
        const Bytes head{19, 0, 56, 0, 0, 0, 4, 0, 0, 0}; // the tag, 4 + 4 runs of 13 bytes, the count
        const auto at = static_cast<std::size_t>(std::search(with.begin(), with.end(), head.begin(), head.end()) - with.begin());
        expect(at < with.size() && with.size() == without.size() + head.size() + 4 * 13, "the writers are one extension of 13 bytes for each run");
        if (at < with.size()) {
            auto rest = with;
            rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(at), rest.begin() + static_cast<std::ptrdiff_t>(at + head.size() + 4 * 13));
            rest[96] = static_cast<std::uint8_t>(rest[96] - 1); // the extension count after the header
            expect(rest == without, "without a mark the replay is the bytes it always was");
            const auto changed = [&](const std::size_t offset, const std::uint8_t value) { auto bytes = with; bytes[at + offset] = value; return bytes; };
            expect(parse_fails(changed(0, 20), codes::replay_malformed), "an unknown extension after the writers is refused");
            for (const std::uint8_t count : {0, 3, 5}) expect(parse_fails(changed(6, count), codes::replay_malformed), "a wrong count of runs is refused");
            expect(parse_fails(changed(18, 0), codes::replay_order) && parse_fails(changed(18, 5), codes::replay_order), "an unknown writer is refused");
            expect(parse_fails(changed(19, 1), codes::replay_order), "a service of the AI is refused");
            expect(parse_fails(changed(14, 0), codes::replay_order), "an empty run is refused");
            expect(parse_fails(changed(14, 9), codes::replay_order), "a run past the last entry is refused");
            auto empty = with;
            empty.erase(empty.begin() + static_cast<std::ptrdiff_t>(at + head.size()), empty.begin() + static_cast<std::ptrdiff_t>(at + head.size() + 4 * 13));
            empty[at + 2] = 4; empty[at + 6] = 0;
            expect(parse_fails(empty, codes::replay_malformed), "an extension without a run is refused");
            for (std::size_t size = at; size < at + head.size() + 4 * 13; ++size)
                expect(!galactic::parse_replay(Bytes(with.begin(), with.begin() + static_cast<std::ptrdiff_t>(size))), "truncated writers are refused");
        }
        const auto parsed = galactic::parse_replay(with), older = galactic::parse_replay(without);
        expect(parsed && parsed.value() == marked && galactic::write_replay(parsed.value()).value() == with, "the writers survive the replay codec");
        expect(older && older.value() == plain && older.value().native_authors.empty(), "a recording without the extension names no writer");
        for (const auto& runs : {Runs{{3, 1, {Writer::ai, 0}}, {1, 1, {Writer::story, 0}}}, Runs{{1, 3, {Writer::ai, 0}}, {3, 1, {Writer::story, 0}}},
                 Runs{{0, 1, {Writer::ai, 0}}}, Runs{{7, 1, {Writer::ai, 0}}}, Runs{{6, 2, {Writer::ai, 0}}}, Runs{{1, 0, {Writer::ai, 0}}},
                 Runs{{1, 1, {Writer::ai, 0}}, {2, 1, {Writer::ai, 0}}}, Runs{{1, 1, {}}}, Runs{{1, 1, {Writer::story, 2}}}}) {
            auto wrong = plain; wrong.native_authors = runs;
            const auto written = galactic::write_replay(wrong);
            expect(!written && written.error().code == codes::replay_order, "runs out of order or range, empty, split or without a writer are not written");
        }
        auto alone = replay; alone.native_authors = {{1, 1, {Writer::ai, 0}}};
        expect(!galactic::write_replay(alone), "writers need a journal");
    }
    {   // WAR-01 (#11872): header flag bit 7 (128), absent asks.
        auto with = replay; with.setup.auto_resolve_always = true;
        const auto flagged = galactic::write_replay(with).value();
        expect(flagged.size() == good.size() && flagged[10] == (good[10] | 128), "the auto-resolve choice is one header flag bit");
        const auto parsed = galactic::parse_replay(flagged).value();
        expect(parsed.setup.auto_resolve_always && !galactic::parse_replay(good).value().setup.auto_resolve_always,
            "the auto-resolve choice survives the replay codec; an absent flag asks");
        expect(galactic::write_replay(parsed).value() == flagged, "a replay with the auto-resolve choice is byte canonical");
    }
    {   // #3148: header extension tag 20 names the auto-resolve rules; the default writes nothing and reads back without it.
        expect(galactic::parse_replay(good).value().setup.auto_resolve_selection == galactic::AutoResolveSelection{},
            "a replay without the extension reads as the original");
        auto with = replay; with.setup.auto_resolve_selection.solver = galactic::AutoResolveSolverId::modern;
        with.setup.auto_resolve_selection.difficulty_modifiers = false;
        with.setup.auto_resolve_selection.fingerprint = 0x123456789abcdef0ULL;
        const auto bytes = galactic::write_replay(with).value();
        expect(bytes.size() > good.size(), "rules that are not the default are written");
        const auto parsed = galactic::parse_replay(bytes).value();
        expect(parsed.setup.auto_resolve_selection == with.setup.auto_resolve_selection && galactic::write_replay(parsed).value() == bytes,
            "the rules survive the replay codec byte for byte");
        expect(galactic::GalacticSession::create(with.setup).value().state_sha256()
            != galactic::GalacticSession::create(replay.setup).value().state_sha256(), "they are part of the hashed state");
        for (int field = 0; field < 3; ++field) {
            auto refused = replay; auto& value = refused.setup.auto_resolve_selection;
            if (field == 0) value.solver = static_cast<galactic::AutoResolveSolverId>(2);
            if (field == 1) value.version = 2;
            if (field == 2) value.fingerprint = 1;
            expect(!galactic::write_replay(refused) && !galactic::GalacticSession::create(refused.setup),
                "rules this build cannot run are refused");
        }
    }
    // Header: magic 8, version 2, flags 2, rules 4, identities 64, seed 8, final tick 8 = 96.
    expect(parse_fails(patched(96, 0xff), codes::replay_malformed), "a hostile player count: EAWR-SIM-0510");
    expect(parse_fails(Bytes(galactic::galactic_replay_max_bytes + 1, 0), codes::replay_resource_limit),
        "an oversize replay: EAWR-SIM-0512");

    // The command records start after the fixed tables; find the first one by its tick and seat.
    const auto first_command = good.size() - 3 * 27 - 12 - 16 - 12;
    expect(good[first_command] == 1 && good[first_command + 8] == 1, "located the first command record");
    expect(parse_fails(patched(first_command + 20, 4), codes::replay_command), "an unknown layer: EAWR-SIM-0514");
    expect(parse_fails(patched(first_command + 21, 13), codes::replay_command), "a reserved session opcode: EAWR-SIM-0514");
    expect(parse_fails(patched(first_command + 20, 2), codes::replay_command), "a reserved galactic opcode: EAWR-SIM-0514");
    expect(parse_fails(patched(first_command + 8, 9), codes::replay_command), "an unknown seat: EAWR-SIM-0514");
    expect(parse_fails(patched(first_command, 5), codes::replay_order), "commands out of canonical order: EAWR-SIM-0513");

    const auto invalid = [&](const std::string_view name, const std::string_view code, const std::function<void(GalacticReplay&)>& change) {
        auto copy = replay;
        change(copy);
        const auto written = galactic::write_replay(copy);
        expect(!written && written.error().code == code, std::string(name) + " is refused by write_replay with " + std::string(code));
        expect(!GalacticSession::from_replay(copy), std::string(name) + ": no session from it");
    };
    invalid("a command at the final tick", codes::replay_order, [](GalacticReplay& copy) { copy.final_tick_count = 4; });
    invalid("a final tick past the limit", codes::replay_resource_limit,
        [](GalacticReplay& copy) { copy.final_tick_count = galactic::galactic_max_ticks + 1; });
    invalid("a repeated key", codes::replay_order, [](GalacticReplay& copy) { copy.commands[1].key = copy.commands[0].key; });
    invalid("debug commands without the flag", codes::replay_command,
        [](GalacticReplay& copy) { copy.setup.debug_commands = false; });
    invalid("a tactical command without a conflict", codes::replay_command, [](GalacticReplay& copy) {
        copy.commands.push_back({{5, {1}, 3}, galactic::TacticalLayerCommand{0, 3, {}}});
    });
    invalid("an oversized tactical payload", codes::replay_command, [](GalacticReplay& copy) {
        copy.commands.push_back({{5, {1}, 3},
            galactic::TacticalLayerCommand{7, 3, Bytes(galactic::galactic_replay_max_payload - 7, 0)}});
    });
    invalid("an invalid setup", codes::invalid_setup, [](GalacticReplay& copy) { copy.setup.seats.front().player = 99; });
    invalid("nine humans in a replay", codes::invalid_setup, [](GalacticReplay& copy) {
        copy.setup.seats.clear();
        for (std::uint32_t id = 1; id <= 9; ++id) copy.setup.seats.push_back({{id}, 1, galactic::SeatKind::human, id - 1, true, 1});
    });
    auto three_sides = replay;
    three_sides.setup.seats.push_back({{3}, 1, galactic::SeatKind::human, 2, true, 3});
    expect(static_cast<bool>(galactic::write_replay(three_sides)) && static_cast<bool>(GalacticSession::from_replay(three_sides)),
        "three human sides in a replay are written and start a session (#8071)");
    // A tactical command with a conflict is a valid record; the galaxy itself refuses it.
    auto with_battle = replay;
    with_battle.commands.push_back({{5, {1}, 3}, galactic::TacticalLayerCommand{7, 3, {9, 9}}});
    const auto battle_bytes = galactic::write_replay(with_battle);
    expect(battle_bytes && galactic::parse_replay(battle_bytes.value()).value() == with_battle,
        "a tactical-layer record round-trips");
    expect(!GalacticSession::from_replay(with_battle), "but a galaxy alone cannot run it");
}

} // namespace

int case_galactic_replay_tests() {
    ability_respawn_default_round_trip();
    raid_codec();
    payloads();
    refusals();
    human_side_round_trip();
    eight_human_sides_round_trip();
    submission_order();
    live_equals_replay();
    if (failures != 0) {
        std::cerr << failures << " galactic replay check(s) failed\n";
        return 1;
    }
    std::cout << "galactic replay contracts passed\n";
    return 0;
}
