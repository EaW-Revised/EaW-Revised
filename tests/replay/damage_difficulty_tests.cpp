// WTA-46 (#735): an AI player's difficulty adjustment scales the maximum hull, hardpoint health
// and shield of everything it owns, and the damage its objects deal. The values are the setup's
// resolved scales (DurabilityTable::difficulty); a player without an entry is Normal.

#include "damage_support.hpp"
#include "eawr/sim/tactical/durability.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace damage_test_support {

namespace {

[[nodiscard]] tactical::DifficultyScale scale(const tactical::PlayerId player, const char* health, const char* shield,
    const char* damage) {
    return {player, decimal(health), decimal(shield), decimal(damage)};
}

[[nodiscard]] std::optional<tactical::TacticalSession> create(const tactical::TacticalSetup& value,
    std::vector<tactical::DifficultyScale> difficulty) {
    auto table = durability();
    table.difficulty = std::move(difficulty);
    auto created = tactical::TacticalSession::create(value, sensors(), table, {}, std::nullopt, combat());
    expect(static_cast<bool>(created), "difficulty session is created");
    if (!created) return std::nullopt;
    return std::move(created).value();
}

[[nodiscard]] const tactical::TacticalInstance* instance(const tactical::TacticalSession& value, const eawr::sim::EntityId id) {
    for (const auto& entry : value.snapshot()->instances()) {
        if (entry.entity_id == id) return &entry;
    }
    return nullptr;
}

// Easy: a frigate spawns with 0.4 hull and hardpoint health and 0.3 shield; a Normal frigate beside
// it, and the Normal player's shooter, keep every authored value.
void test_difficulty_maxima() {
    const auto setup_value = setup({unit(1, frigate_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(900, 0), true),
        unit(3, shooter_type, 2, at(900, 400), true)});
    auto value = create(setup_value, {scale(2, "0.4", "0.3", "0.6")});
    if (!value) return;
    const auto normal = value->durability_state(1);
    const auto easy = value->durability_state(2);
    const auto easy_shooter = value->durability_state(3);
    expect(normal && normal->hull == units(600) && normal->shields == units(100) && normal->hardpoints[0] == units(90),
        "WTA-46: a Normal player's frigate keeps its authored hull, shield and hardpoint health");
    // The scales are Q24 decimals (0.4 is not exact), so a scaled maximum is the product within a few raw units.
    expect(easy && close_to(easy->hull, 240, 1e-3) && close_to(easy->shields, 30, 1e-3) && close_to(easy->hardpoints[0], 36, 1e-3),
        "WTA-46: an Easy player's frigate spawns with 0.4 hull and hardpoints and 0.3 shield");
    expect(easy_shooter && close_to(easy_shooter->hull, 800, 1e-3), "WTA-46: the scale applies to every type the player owns");
    const auto* shown = instance(*value, 2);
    expect(shown && shown->durability && close_to(shown->durability->max_hull, 240, 1e-3)
            && shown->durability->hull == shown->durability->max_hull && shown->durability->max_shields
            && close_to(*shown->durability->max_shields, 30, 1e-3)
            && close_to(shown->durability->hardpoints[0].max_health, 36, 1e-3),
        "WTA-46: the snapshot reports the scaled maxima");
    const auto* plain = instance(*value, 1);
    expect(plain && plain->durability && plain->durability->max_hull == units(600) && plain->durability->max_shields == units(100),
        "WTA-46: a Normal unit's snapshot keeps the authored maxima");
    // A scale that is 1 builds nothing: the profiles are the table's own.
    auto neutral = create(setup_value, {scale(2, "1", "1", "1")});
    if (!neutral) return;
    const auto same = neutral->durability_state(2);
    expect(same && same->hull == units(600) && same->shields == units(100), "WTA-46: a Normal entry changes nothing");
}

// A unit the Easy player buys and brings in enters with the scaled maxima.
void test_difficulty_reinforcement() {
    const auto staged = setup({unit(1, station_type, 1, at(-2000, 0)), unit(2, shooter_type, 2, at(300, 0), true)});
    tactical::EconomyRules economy;
    economy.players = {{1, units(1000), 25, false, Fixed{}}, {2, units(1000), 25, true, units(180)}};
    tactical::StationMenu menu;
    menu.station = station_type;
    menu.faction = 1;
    menu.options = {{shooter_type, tactical::BuildKind::unit, tactical::BuildQueue::units, units(100), 1, 1, 1, true}};
    economy.menus = {std::move(menu)};
    economy.vulnerability = units(-3);
    economy.vulnerability_frames = 150;
    auto table = durability();
    table.difficulty = {scale(1, "0.4", "0.3", "1")};
    auto created = tactical::TacticalSession::create(staged, sensors(), table, {}, std::nullopt, combat(), {}, {}, economy);
    expect(static_cast<bool>(created), "the reinforcement session is created");
    if (!created) return;
    auto value = std::move(created).value();
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::BuyPayload{shooter_type}})), "the Easy player buys the unit");
    static_cast<void>(run(value, 5));
    const auto id = value.next_entity_id();
    expect(static_cast<bool>(value.submit({{5, 1, 1}, {}, tactical::ReinforcePayload{shooter_type, at(0, 0)}})),
        "the Easy player brings it in");
    static_cast<void>(run(value, 3));
    const auto arrived = value.durability_state(id);
    expect(arrived && close_to(arrived->hull, 800, 1e-3), "WTA-46: a purchased reinforcement enters with 0.4 hull");
    const auto* shown = instance(value, id);
    expect(shown && shown->durability && close_to(shown->durability->max_hull, 800, 1e-3), "WTA-46: and reports the scaled maximum");
}

// The shooter's owner's damage scale multiplies every projectile's damage: the same battle with 0.6
// takes 0.6 of the shield, from the same hits.
void test_difficulty_damage() {
    const auto battle = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(300, 0), true)});
    const auto shield_lost = [&](std::vector<tactical::DifficultyScale> difficulty) {
        auto value = create(battle, std::move(difficulty));
        if (!value) return std::pair<std::size_t, std::int64_t>{};
        const auto tally = run(*value, 60);
        const auto health = value->durability_state(2);
        expect(health && health->hull == units(600), "the sample stays on the shield");
        return std::pair<std::size_t, std::int64_t>{tally.hits, health ? units(100).raw() - health->shields.raw() : 0};
    };
    const auto normal = shield_lost({});
    const auto easy = shield_lost({scale(1, "1", "1", "0.6")});
    const auto other_player = shield_lost({scale(2, "1", "1", "0.6")});
    expect(normal.first > 0 && normal.second > 0, "the Normal shooter hits and the shield drops");
    expect(easy.first == normal.first, "the damage scale does not change what is hit");
    expect(std::abs(static_cast<double>(easy.second) - 0.6 * static_cast<double>(normal.second)) < static_cast<double>(one) / 8,
        "WTA-46: an Easy shooter deals 0.6 of the damage");
    expect(other_player == normal, "WTA-46: a scale on the target's owner does not change the damage it takes");
}

void test_story_difficulty() {
    auto start = setup({unit(1, frigate_type, 2, at(0, 0)), unit(2, frigate_type, 2, at(900, 0))});
    start.story.emplace();
    const auto half = scale(2, "0.5", "0.5", "2");
    auto world = create(start, {half});
    if (!world) return;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    expect(world->submit({{0, 2, 0}, {1}, tactical::DamagePayload{units(75), tactical::hull_target}})
        && world->submit({{0, 2, 1}, {2}, tactical::DamagePayload{units(15), tactical::hull_target}})
        && world->step(executor), "damage the hull of one ship and the shields of another");
    const auto hull = world->durability_state(1).value().hull;
    const auto shields = world->durability_state(2).value().shields;
    expect(hull > Fixed{} && hull < units(300) && shields > Fixed{} && shields < units(50), "partly damaged ships");

    const auto old_bytes = tactical::write_replay(world->record()).value();
    const auto old = tactical::parse_replay(old_bytes).value();
    auto legacy = create(old.setup, {half});
    if (!legacy) return;
    for (const auto& command : old.commands) expect(bool(legacy->submit(command)), "old input submits");
    expect(legacy->step(executor) && legacy->state_sha256() == world->state_sha256()
        && tactical::write_replay(legacy->record()).value() == old_bytes, "pre-switch recording retains entry scales and bytes");

    const tactical::PlayerCommand human{{1, 1, 0}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::switch_control, 2, false}};
    expect(world->submit(human) && world->step(executor), "Human switch steps");
    expect(!world->durability().difficulty_of(2) && world->durability_state(1)->hull == hull
        && world->durability_state(2)->shields == shields && world->durability_state(2)->hardpoints[0] == units(45),
        "AI to Human keeps the damaged points without filling the larger maxima");

    const auto change_ai = [&](Fixed health, Fixed shield) {
        tactical::ScriptStoryPayload change{tactical::StoryCommand::switch_control, 2, true};
        change.difficulty.hull = health;
        change.difficulty.shields = shield;
        expect(world->submit({{world->completed_tick(), 1, 0}, {}, change}) && world->step(executor), "AI switch steps");
    };
    change_ai(units(2), units(3));
    expect(world->durability_state(1)->hull.raw() == 2 * hull.raw()
        && world->durability_state(2)->shields.raw() == 3 * shields.raw()
        && world->durability_state(2)->hardpoints[0] == units(90), "Human to AI keeps all three fractions");
    change_ai(decimal("0.5"), decimal("0.25"));
    const auto replaced_shields = std::min(units(25).raw(), 3 * shields.raw() / 4);
    expect(world->durability_state(1)->hull == hull && world->durability_state(2)->shields.raw() == replaced_shields
        && world->durability_state(2)->hardpoints[0] == units(45),
        "AI replacement multiplies by the new factors alone");
    change_ai(decimal("0.5"), decimal("0.25"));
    expect(world->durability_state(1)->hull.raw() == hull.raw() / 2
        && world->durability_state(2)->shields.raw() == replaced_shields / 4
        && world->durability_state(2)->hardpoints[0].raw() == units(45).raw() / 2,
        "distinct types with equal factors still scale the remaining points");

    auto full = create(start, {scale(2, "2", "3", "1")});
    if (!full) return;
    auto remove = human; remove.key.tick = 0;
    expect(full->submit(remove) && full->step(executor) && full->durability_state(1)->hull == units(600)
        && full->durability_state(1)->shields == units(100) && full->durability_state(1)->hardpoints[0] == units(90),
        "AI to Human clamps excess points to the unscaled maxima");

    auto bytes = tactical::encode_command_body(human, start).value();
    expect(bytes.size() == 80 && tactical::decode_command_body(bytes, start).value() == human, "action 10 body round trip");
    bytes.pop_back();
    expect(!tactical::decode_command_body(bytes, start), "short switch refused");
    bytes.insert(bytes.end(), {0, 0});
    expect(!tactical::decode_command_body(bytes, start), "long switch refused");
    bytes.pop_back();
    bytes[25] = 1; // AI flag
    for (unsigned index = 0; index < 5; ++index) {
        auto invalid = bytes;
        invalid[32 + index * 8 + 7] = 0x80; // negative raw multiplier
        const auto decoded = tactical::decode_command_body(invalid, start);
        expect(!decoded && decoded.error().message.find("out of range") != std::string::npos, "negative switch factor refused by range");
    }
}

void test_difficulty_validation() {
    auto table = durability();
    table.difficulty = {scale(1, "0.4", "0.3", "0.6"), scale(2, "0.75", "0.5", "1.8")};
    expect(static_cast<bool>(tactical::validate_durability(table)), "the Easy and Hard scales are valid");
    table.difficulty = {scale(2, "1", "1", "1"), scale(1, "1", "1", "1")};
    expect(!tactical::validate_durability(table), "difficulty players must strictly increase");
    table.difficulty = {scale(1, "0", "1", "1")};
    expect(!tactical::validate_durability(table), "a zero health scale is rejected");
    table.difficulty = {scale(1, "1", "0", "0")};
    expect(static_cast<bool>(tactical::validate_durability(table)), "a zero shield and damage scale are allowed");
    table.difficulty = {scale(1, "257", "1", "1")};
    expect(!tactical::validate_durability(table), "a scale above the bound is rejected");
    table.difficulty = {scale(1, "16", "1", "1")};
    expect(static_cast<bool>(tactical::validate_durability(table)), "a scale that keeps every hull inside the health limit is valid");
    table.profiles[0].max_hull = units(tactical::max_hull_health / 16 + 1);
    expect(static_cast<bool>(tactical::validate_durability(table)), "a scale that pushes a hull past the health limit saturates");
    eawr::core::LoadNoteBuffer buffer;
    tactical::normalize_durability(table, buffer);
    eawr::core::LoadNoteCollector collector; collector.merge(buffer);
    const auto notes = collector.snapshot();
    auto shield_profile = table.profiles[0];
    shield_profile.max_shields = units(1 << 22);
    const auto shield_scale = scale(1, "1", "128", "1");
    const auto scaled_shield = tactical::scale_profile(shield_profile, shield_scale);
    expect(scaled_shield && scaled_shield.value().max_shields == units(1LL << 29),
        "valid scaled shields remain above the ordinary health bound");
    const auto scaled = tactical::scale_profile(table.profiles[0], table.difficulty[0]);
    expect(scaled && scaled.value().max_hull == units(tactical::max_hull_health),
        "scaled hull saturates at the supported maximum");
    expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) { return note.code == "EAWR-LOAD-0103"; }),
        "scaled hull saturation records a note");
    expect(table.difficulty_of(1) != nullptr && table.difficulty_of(2) == nullptr, "difficulty_of finds the player's entry");
}

} // namespace

void test_difficulty() {
    test_story_difficulty();
    test_difficulty_validation();
    test_difficulty_maxima();
    test_difficulty_reinforcement();
    test_difficulty_damage();
}

} // namespace damage_test_support
