// DC-4 #8372: the tactical debug command (replay opcode 55). Wire round trip, the allow-list, the permission gate,
// live == replay, the derived cheat marker and the battle-debug save section.
#include "../support/check.hpp"
#include "ability_fixtures.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace ability_tests { eawr::testing::Checker local_checker; }

namespace {

namespace tactical = eawr::sim::tactical;
namespace checkpoint = eawr::checkpoint;

eawr::testing::Checker checker;

void expect(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr, "FAIL: "); }

tactical::TacticalSetup base_setup(const bool permitted) {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 0, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 1, 1}, {11, 1, 2}};
    setup.debug_permitted = permitted;
    return setup;
}

tactical::PlayerCommand debug_command(const std::uint64_t tick, const std::uint64_t sequence, const std::vector<std::uint64_t> units,
    tactical::CommandPayload payload) {
    tactical::PlayerCommand command{{tick, 1, sequence}, units, std::move(payload)};
    command.debug = true;
    return command;
}

// Two debug commands: invulnerability of unit 10 at tick 0, despawn of unit 11 at tick 1.
std::vector<tactical::PlayerCommand> script() {
    return {debug_command(0, 0, {10}, tactical::ScriptInvulnerablePayload{true}),
        debug_command(1, 1, {11}, tactical::ScriptDespawnPayload{})};
}

std::vector<std::uint8_t> read_bytes(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_wire() {
    tactical::TacticalReplay replay{base_setup(true), 4, script()};
    const auto bytes = tactical::write_replay(replay);
    expect(static_cast<bool>(bytes), "a permitted battle's debug commands encode");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(parsed && parsed.value().setup.debug_permitted && parsed.value().commands == replay.commands,
        "the debug permission and every debug command round trip");
    expect(parsed && tactical::write_replay(parsed.value()).value() == bytes.value(), "one encoding per replay");
    // The header carries tag 21; the command record carries opcode 55 and the inner opcode in the flags byte.
    const std::array<std::uint8_t, 4> tag{static_cast<std::uint8_t>(tactical::replay_extension_debug_permitted), 0, 4, 0};
    expect(std::search(bytes.value().begin(), bytes.value().end(), tag.begin(), tag.end()) != bytes.value().end(),
        "header tag 21 is written");
    const std::array<std::uint8_t, 4> record{55, 34, 0, 0};
    expect(std::search(bytes.value().begin(), bytes.value().end(), record.begin(), record.end()) != bytes.value().end(),
        "the invulnerable debug command is opcode 55 with inner opcode 34");

    // Allow-list: an inner opcode that is not listed is refused on parse, whatever the permission.
    for (const std::uint8_t inner : {std::uint8_t{3}, std::uint8_t{2}, std::uint8_t{50}, std::uint8_t{55}, std::uint8_t{0}}) {
        auto forged = bytes.value();
        const auto at = std::search(forged.begin(), forged.end(), record.begin(), record.end());
        if (at == forged.end()) break;
        *(at + 1) = inner;
        expect(!tactical::parse_replay(forged), "a debug command wrapping inner opcode " + std::to_string(inner) + " is refused");
    }
    // An unassigned outer opcode inside the supported range must fail as unsupported, even with a valid record length.
    {
        auto forged = bytes.value();
        const auto at = std::search(forged.begin(), forged.end(), record.begin(), record.end());
        if (at != forged.end()) {
            constexpr std::uint8_t unassigned = 64;
            *at = unassigned;
            *(at + 1) = 0;
            const auto refused = tactical::parse_replay(forged);
            expect(!refused && refused.error().code == tactical::diagnostic_codes::version
                && refused.error().message.starts_with("unsupported opcode " + std::to_string(unassigned) + " "),
                "an unassigned outer opcode is refused as unsupported");
        }
    }
    // ... and on encode: a payload outside the allow-list cannot be marked debug.
    tactical::TacticalReplay listed{base_setup(true), 2,
        {debug_command(0, 0, {10}, tactical::AttackPayload{11})}};
    expect(!tactical::write_replay(listed), "a debug command cannot carry an attack order");
    listed.commands = {debug_command(0, 0, {}, tactical::BuyPayload{1})};
    expect(!tactical::write_replay(listed), "a debug command cannot carry a buy");

    // The permission is part of the agreed setup: without tag 21 every debug command is refused.
    tactical::TacticalReplay unpermitted{base_setup(false), 4, script()};
    expect(!tactical::write_replay(unpermitted), "a battle without the debug tag refuses to record a debug command");
    auto stripped = bytes.value();
    // Remove the 8-byte tag record (tag u16, length u16, version u32) and shrink the header length: the parse refuses.
    const auto found = std::search(stripped.begin(), stripped.end(), tag.begin(), tag.end());
    if (found != stripped.end()) {
        stripped.erase(found, found + 8);
        expect(!tactical::parse_replay(stripped), "a replay with debug commands but no permission tag does not parse");
    }
}

void test_clean_bytes(const std::string& fixtures) {
    // Absent tag = off: the recorded fixture and a plain session write exactly the bytes they always did.
    const auto legacy = read_bytes(fixtures + "/tactical-v2.eawr-replay");
    const auto replay = tactical::parse_replay(legacy);
    expect(replay && !replay.value().setup.debug_permitted, "an existing replay reads as debug off");
    expect(replay && tactical::write_replay(replay.value()).value() == legacy, "debug off keeps every fixture byte");
}

void test_gate() {
    auto denied = tactical::TacticalSession::create(base_setup(false));
    auto allowed = tactical::TacticalSession::create(base_setup(true));
    expect(denied && allowed, "both sessions create");
    if (!denied || !allowed) return;
    expect(!denied.value().debug_permitted() && allowed.value().debug_permitted(), "the session reports its permission");
    const auto command = debug_command(0, 0, {10}, tactical::ScriptInvulnerablePayload{true});
    expect(!denied.value().submit(command), "submit refuses a debug command without permission");
    expect(static_cast<bool>(allowed.value().submit(command)), "submit accepts it with permission");
    tactical::SeatBinding binding{{1}, 1};
    tactical::SeatCommand intent{{0, {1}, 0}, 1, {10}, tactical::ScriptInvulnerablePayload{true}, true};
    expect(static_cast<bool>(tactical::admit_human_command(binding, intent)), "admission passes an allow-listed debug command");
    expect(!denied.value().submit_human(binding, intent, 0), "a human seat is refused without permission");
    intent.payload = tactical::AttackPayload{11};
    expect(!tactical::admit_human_command(binding, intent), "admission refuses a debug command wrapping a non-listed payload");
    intent.debug = false;
    intent.payload = tactical::ScriptInvulnerablePayload{true};
    expect(!tactical::admit_human_command(binding, intent), "the same payload without the debug marker stays engine-only");
    tactical::SeatCommand ok{{0, {1}, 0}, 1, {10}, tactical::ScriptInvulnerablePayload{true}, true};
    auto routed = allowed.value().submit_human(binding, ok, 5);
    expect(routed && routed.value().command.debug && routed.value().command.key.sequence == 5,
        "a human seat's debug command is routed with the permission on and keeps its marker");
}

std::vector<std::string> run_hashes(tactical::TacticalSession& session, const unsigned ticks) {
    std::vector<std::string> hashes;
    for (unsigned tick = 0; tick < ticks; ++tick) {
        auto stepped = session.step(eawr::sim::InlineExecutor{});
        if (!stepped) { hashes.push_back("error:" + stepped.error().message); break; }
        hashes.push_back(stepped.value().state_sha256);
    }
    return hashes;
}

void test_live_equals_replay_and_marker() {
    auto live = tactical::TacticalSession::create(base_setup(true));
    expect(static_cast<bool>(live), "live session creates");
    if (!live) return;
    for (const auto& command : script()) expect(static_cast<bool>(live.value().submit(command)), "debug command submits");
    expect(live.value().debug_use().count == 0, "no debug command has executed before the first tick");
    const auto live_hashes = run_hashes(live.value(), 4);
    expect(live_hashes.size() == 4, "the battle runs");
    const auto use = live.value().debug_use();
    expect(use.count == 2 && use.first_tick == 0 && use.last_tick == 1 && use.last_opcode == 40,
        "the cheat marker is read off the executed commands: count, first tick, last tick, last inner opcode");
    const auto snapshot = live.value().snapshot();
    expect(snapshot && snapshot->debug_use() == use, "the published snapshot carries the same tally");
    expect(snapshot && snapshot->instances().size() == 1, "the despawn debug command removed unit 11 through its own path");

    const auto recorded = tactical::write_replay(live.value().record());
    expect(static_cast<bool>(recorded), "the live battle records");
    if (!recorded) return;
    const auto parsed = tactical::parse_replay(recorded.value());
    expect(static_cast<bool>(parsed), "the recording parses");
    if (!parsed) return;
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), tactical::TacticalContent{});
    expect(static_cast<bool>(replayed), "the recording replays");
    if (!replayed) return;
    expect(run_hashes(replayed.value(), 4) == live_hashes, "live == replay: every per-tick hash agrees");
    expect(replayed.value().debug_use() == use, "the replayed battle reads the same marker");

    auto clean = tactical::TacticalSession::create(base_setup(true));
    if (clean) {
        run_hashes(clean.value(), 4);
        expect(clean.value().debug_use().count == 0, "a permitted battle that used nothing is clean");
        expect(clean.value().snapshot()->debug_use().count == 0, "its snapshot says so");
    }
}

// #9971: the console `kill` destroys any hull, whatever part of the damage the unit takes at that moment.
void test_kill_ignores_the_take_mode() {
    using eawr::sim::math::Fixed;
    const auto units = [](const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
    const auto kill = tactical::DamagePayload{units(16 * tactical::max_hull_health), tactical::hull_target};
    for (const bool rules : {true, false}) {
        const std::string label = rules ? " (damage rules)" : " (raw damage)";
        const auto battle = [&](const Fixed take_mode) {
            tactical::DurabilityTable health;
            health.profiles = {{1, units(3'000'000'000), {}, false, {}}, {2, units(1000), {}, false, {}}};
            if (rules) health.damage.emplace().shield_recharge_frames = 30;
            tactical::AbilityProfile mode;
            mode.kind = tactical::AbilityKind::invulnerability;
            mode.expiration_frames = 50;
            mode.modifiers.take_damage = take_mode;
            tactical::AbilityTable abilities;
            abilities.profiles = {{1, {mode}, false}};
            auto created = tactical::TacticalSession::create(base_setup(true), {}, health, {}, std::nullopt, {}, {}, abilities);
            expect(static_cast<bool>(created), "a battle with a 3,000,000,000 hull creates" + label);
            if (created) expect(static_cast<bool>(created.value().submit({{0, 1, 0}, {10},
                tactical::AbilityPayload{mode.kind, tactical::AbilityAction::activate}})), "the ability order submits" + label);
            return created;
        };
        for (const auto factor : {Fixed::from_raw(Fixed::scale / 2), units(2)}) {
            auto world = battle(factor);
            if (!world) return;
            expect(static_cast<bool>(world.value().submit(debug_command(2, 1, {10}, kill))), "the console kill submits" + label);
            run_hashes(world.value(), 2);
            expect(world.value().durability_state(10).has_value(), "the unit stands before the kill" + label);
            run_hashes(world.value(), 1);
            expect(!world.value().durability_state(10), "the console kill destroys a large hull whose damage factor is not 1" + label);
        }
        auto scripted = battle(Fixed::from_raw(Fixed::scale / 2));
        if (!scripted) return;
        expect(static_cast<bool>(scripted.value().submit({{2, 1, 1}, {10}, kill})), "the scripted hit submits" + label);
        run_hashes(scripted.value(), 3);
        const auto hit = scripted.value().durability_state(10);
        expect(hit && hit->hull == units(3'000'000'000 - tactical::max_hit_amount_whole),
            "WAB-66: other scripted damage still takes the factor and its cap" + label);
        auto immune = battle(Fixed{});
        if (!immune) return;
        expect(static_cast<bool>(immune.value().submit(debug_command(2, 1, {10}, kill))), "the console kill submits" + label);
        run_hashes(immune.value(), 3);
        const auto whole = immune.value().durability_state(10);
        expect(whole && whole->hull == units(3'000'000'000), "a unit that takes no damage at all survives the console kill, as before" + label);
    }
}

// The unit, credit and creation payloads the toy battle above leaves out, against a battle with content; one a tick.
std::vector<tactical::PlayerCommand> content_script() {
    using ability_tests::at;
    using ability_tests::units;
    const auto quarter = tactical::yaw_rotation(ability_tests::Fixed::from_integer(90).value());
    return {debug_command(0, 0, {}, tactical::CreditGrantPayload{units(5000)}),
        debug_command(1, 1, {3}, tactical::DamagePayload{units(900)}),
        debug_command(2, 2, {}, tactical::ScriptCreateObjectPayload{ability_tests::corvette_type, 1, at(900, 900),
            tactical::console_spawn_reference(2)}),
        debug_command(3, 3, {2}, tactical::ScriptChangeOwnerPayload{2}),
        debug_command(4, 4, {1}, tactical::ScriptTeleportPayload{3}),
        debug_command(5, 5, {2}, tactical::ScriptTeleportPositionPayload{at(-700, 800)}),
        debug_command(6, 6, {1}, tactical::ScriptTeleportPositionPayload{at(500, -600), quarter.value()}),
        debug_command(7, 7, {2}, tactical::ScriptFaceImmediatePayload{at(-700, 5000)})};
}

tactical::EconomyRules content_economy() {
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints = {tactical::FootprintProfile{ability_tests::corvette_type, std::nullopt, ability_tests::Fixed{}}};
    return economy;
}

void check_content_effects(const tactical::TacticalSession& session, const std::string& at_workers) {
    using ability_tests::at;
    std::int64_t credits = 0;
    for (const auto& ledger : session.ledgers()) if (ledger.player == 1) credits = ledger.credits.raw();
    expect(credits == ability_tests::units(5000).raw(), "the credit grant reached the issuer's ledger" + at_workers);
    const auto hit = session.durability_state(3);
    // 900 damage takes the 700 shield points and leaves less than the full 3600 hull.
    expect(hit && hit->hull < ability_tests::units(3600), "the damage reached the hull" + at_workers);
    expect(session.units().size() == 4 && session.script_references().size() == 1, "one object was created" + at_workers);
    const auto corvette = session.unit_state(1);
    const auto frigate = session.unit_state(2);
    expect(frigate && frigate->owner == 2, "the unit changed its owner" + at_workers);
    const auto quarter = tactical::yaw_rotation(ability_tests::Fixed::from_integer(90).value());
    expect(corvette && corvette->position == at(500, -600) && corvette->rotation == quarter.value(),
        "the teleport with a facing set position and facing" + at_workers);
    expect(frigate && frigate->position == at(-700, 800) && !(frigate->rotation == ability_tests::math::identity_quat()),
        "the teleport to a point and the immediate facing both applied" + at_workers);
}

void test_content_payloads() {
    const auto make = [] {
        auto setup = ability_tests::setup();
        setup.debug_permitted = true;
        return setup;
    };
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto label = " (" + std::to_string(workers) + " workers)";
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto play = [&](tactical::TacticalSession& session) {
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 12; ++tick) {
                auto stepped = session.step(executor);
                if (!stepped) { hashes.push_back("error:" + stepped.error().message); break; }
                if (tick == 4) {
                    const auto moved = session.unit_state(1);
                    const auto target = session.unit_state(3);
                    expect(moved && target && moved->position == target->position && moved->rotation == target->rotation,
                        "the teleport onto a unit took its position and facing" + label);
                }
                for (const auto& event : stepped.value().snapshot->events())
                    expect(event.kind != tactical::EventKind::order_rejected, "no debug command is rejected" + label);
                hashes.push_back(stepped.value().state_sha256);
            }
            return hashes;
        };
        auto live = tactical::TacticalSession::create(make(), {}, ability_tests::durability(), ability_tests::motion(), std::nullopt,
            {}, {}, {}, content_economy());
        expect(static_cast<bool>(live), "the content battle creates" + label);
        if (!live) return;
        for (const auto& command : content_script())
            expect(static_cast<bool>(live.value().submit(command)), "a debug command submits" + label);
        const auto hashes = play(live.value());
        expect(hashes.size() == 12, "the content battle runs" + label);
        check_content_effects(live.value(), label);
        expect(live.value().debug_use().count == content_script().size(), "every debug command counts as a cheat" + label);
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same battle" + label);

        const auto bytes = tactical::write_replay(live.value().record());
        expect(static_cast<bool>(bytes), "the content battle records" + label);
        if (!bytes) return;
        // Whatever a debug command may be submitted and recorded with, the parser has to read back.
        const auto parsed = tactical::parse_replay(bytes.value());
        expect(static_cast<bool>(parsed), "the content recording parses: " + (parsed ? std::string() : parsed.error().message) + label);
        if (!parsed) return;
        expect(parsed.value().commands == content_script(), "every debug payload round trips" + label);
        auto replayed = tactical::TacticalSession::from_replay(parsed.value(), {}, ability_tests::durability(), ability_tests::motion(),
            std::nullopt, {}, {}, {}, content_economy());
        expect(static_cast<bool>(replayed), "the content recording replays" + label);
        if (!replayed) return;
        expect(play(replayed.value()) == hashes, "live == replay with content" + label);
        check_content_effects(replayed.value(), " in the replay" + label);
    }
}

void test_save_section() {
    namespace cp = checkpoint;
    const eawr::sim::InlineExecutor executor;
    const cp::TacticalSessionFactory factory = [](const tactical::TacticalReplay& log) {
        return tactical::TacticalSession::from_replay(log, tactical::TacticalContent{});
    };
    auto setup = base_setup(true);
    const auto build = cp::tactical_identities(setup.content_identity);
    const auto seats = cp::default_seats(setup);

    auto clean = tactical::TacticalSession::create(setup);
    auto used = tactical::TacticalSession::create(setup);
    if (!clean || !used) { expect(false, "sessions create"); return; }
    for (const auto& command : script()) static_cast<void>(used.value().submit(command));
    run_hashes(clean.value(), 4);
    run_hashes(used.value(), 4);

    const auto clean_bytes = cp::save_tactical_checkpoint(clean.value(), clean.value().pending_commands(), seats, build);
    const auto used_bytes = cp::save_tactical_checkpoint(used.value(), used.value().pending_commands(), seats, build);
    expect(clean_bytes && used_bytes, "both battles save");
    if (!clean_bytes || !used_bytes) return;
    const auto clean_parsed = cp::parse_checkpoint(clean_bytes.value());
    const auto used_parsed = cp::parse_checkpoint(used_bytes.value());
    expect(clean_parsed && !clean_parsed.value().find(cp::SectionId::battle_debug), "a clean save has no battle-debug section");
    expect(used_parsed && used_parsed.value().find(cp::SectionId::battle_debug), "a cheated save carries the battle-debug section");

    auto loaded = cp::load_tactical_checkpoint(used_bytes.value(), build, factory, executor);
    expect(loaded && loaded.value().session.debug_use() == used.value().debug_use(),
        "the marker survives a save and load: the loaded battle reads the same tally");
    expect(loaded && cp::save_tactical_checkpoint(loaded.value().session, loaded.value().session.pending_commands(), loaded.value().seats,
        build).value() == used_bytes.value(), "a loaded cheated battle saves the same bytes");
    expect(static_cast<bool>(cp::load_tactical_checkpoint(clean_bytes.value(), build, factory, executor)), "a clean save loads");

    if (used_parsed) {
        // The section must say what the battle's own log says: removed or altered, the load is refused.
        auto removed = used_parsed.value();
        std::erase_if(removed.sections, [](const cp::Section& section) {
            return section.id == static_cast<std::uint16_t>(cp::SectionId::battle_debug);
        });
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(removed).value(), build, factory, executor),
            "a cheated battle's save without its marker is refused");
        auto altered = used_parsed.value();
        for (auto& section : altered.sections)
            if (section.id == static_cast<std::uint16_t>(cp::SectionId::battle_debug)) section.bytes[4] ^= 1U;
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(altered).value(), build, factory, executor),
            "an altered marker is refused");
    }
    if (clean_parsed) {
        auto forged = clean_parsed.value();
        forged.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::battle_debug), cp::battle_debug_section_version, false,
            std::vector<std::uint8_t>(32, 0)});
        std::sort(forged.sections.begin(), forged.sections.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(forged).value(), build, factory, executor),
            "a marker on a clean battle is refused");
    }
}

} // namespace

int main(const int argc, const char* const argv[]) {
    if (argc != 2) {
        std::cerr << "usage: tactical_debug_command_tests <fixture-dir>\n";
        return 2;
    }
    test_wire();
    test_clean_bytes(argv[1]);
    test_gate();
    test_live_equals_replay_and_marker();
    test_kill_ignores_the_take_mode();
    test_content_payloads();
    test_save_section();
    const int fixture_failures = ability_tests::local_checker.finish();
    return checker.finish() != 0 || fixture_failures != 0 ? 1 : 0;
}
