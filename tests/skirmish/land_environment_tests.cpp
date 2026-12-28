#include "eawr/checkpoint/tactical.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <iostream>
#include <set>
#include <string_view>

// The environment records of a land map (#3224) and the weather that runs in the drawn one (#3225): docs/behaviour/walks/land-environment.md,
// WLEN-01..14.
namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

// The two lists the start makes of a map's records, one row each.
void set_records(TacticalContent& rules, std::vector<LandEnvironment> rows) {
    rules.land.lights.clear();
    for (const auto& row : rows) rules.land.lights.push_back({static_cast<std::int32_t>(row.weather_category), row.name == "Cinematic"});
    rules.land.environments = std::move(rows);
}

void map_records() {
    const auto text = [](std::uint32_t id, std::string_view value) {
        assets::RawField field{id, 0, {}};
        for (const auto letter : value) field.bytes.push_back(static_cast<std::byte>(letter));
        field.bytes.push_back(std::byte{});
        return field;
    };
    const auto category = [](std::uint8_t low, std::uint8_t high) {
        return assets::RawField{0x13, 0, {std::byte{low}, std::byte{0}, std::byte{0}, std::byte{high}}};
    };
    assets::Map map;
    map.kind = assets::MapKind::land;
    assets::EnvironmentDescriptor rain, bare, negative, longer, shorter;
    rain.name = "Noon_Rain";
    rain.fields = {category(1, 0), text(0x29, "RAIN_RANDOM")};
    negative.name = "Odd";
    negative.fields = {category(4, 0x80), {0x29, 0, {std::byte{'X'}}}};
    longer.fields = {category(2, 0)};
    longer.fields.front().bytes.push_back(std::byte{9});
    shorter.fields = {category(2, 0)};
    shorter.fields.front().bytes.pop_back();
    map.environments = {rain, bare, negative, longer, shorter};
    const auto rows = skirmish::land_environments(map);
    expect(rows == std::vector<LandEnvironment>{{"Noon_Rain", 1, "RAIN_RANDOM"}, {"", 1, ""}, {"Odd", 0, ""}, {"", 2, ""}, {"", 1, ""}},
        "name, category and scenario are read; no or a short category is 1, a negative one 0, and an unterminated name is none");
    const auto lights = skirmish::land_lights(map);
    expect(std::equal(lights.begin(), lights.end(), rows.begin(), rows.end(), [](const auto& light, const auto& row) {
        return light.weather == static_cast<std::int32_t>(row.weather_category) && light.cinematic == (row.name == "Cinematic");
    }), "the draw and the weather read the same records of the map");
    map.kind = assets::MapKind::space;
    expect(skirmish::land_environments(map).empty(), "a space map has no land environments");
}

TacticalContent content() {
    TacticalContent result;
    result.domain = BattleDomain::land;
    result.land_terrain = make_field(std::vector<std::string>(20, std::string(20, '.'))).terrain;
    result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    LandCompanyBinding binding;
    binding.type = 11; binding.company.id = "synthetic-company";
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = 1;
    binding.company.team_collision_class = units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    units::LandCompanyMember member;
    member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
    member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    binding.members.push_back({12, {whole(80), whole(120), whole(150), whole(2), whole(1), false, units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    result.land.companies.push_back(std::move(binding));
    return result;
}

TacticalSetup setup(const std::uint64_t seed) {
    TacticalSetup result;
    result.domain = BattleDomain::land;
    result.seed = seed;
    result.content_identity[0] = 7;
    result.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    for (sim::EntityId id = 1; id <= 2; ++id) {
        UnitState unit;
        unit.entity_id = id; unit.type_id = 11; unit.owner = static_cast<PlayerId>(id);
        unit.position = {whole(60), whole(static_cast<std::int64_t>(id) * 120), {}};
        result.units.push_back(unit);
    }
    return result;
}

Fixed tenths(const std::int64_t value) { return Fixed::from_ratio(value, 10).value(); }
LandWeatherPattern pattern(LandWeatherType type, std::int64_t strength, std::int64_t duration, std::int64_t ease) {
    LandWeatherPattern row;
    row.type = type; row.intensity = tenths(strength); row.duration = whole(duration); row.ease_out = whole(ease);
    return row;
}
// Clear, a light and a heavy rain, then snow: each gate case of WLEN-08 and WLEN-11 once per round.
LandWeatherScenario mixed() {
    LandWeatherScenario result{"Rain_Random", "p_rain", {pattern(LandWeatherType::clear, 0, 4, 2),
        pattern(LandWeatherType::rain, 4, 4, 2), pattern(LandWeatherType::rain, 8, 4, 2), pattern(LandWeatherType::snow, 6, 4, 2)}};
    result.patterns[1].lightning = whole(1); result.patterns[2].lightning = whole(3);
    result.patterns[2].fog_alpha = tenths(3);
    return result;
}

void session_state() {
    auto rules = content();
    const auto bare = take(TacticalSession::create(setup(9), rules));
    expect(!bare.land_weather(), "a map without records has no weather");
    const auto plain_bytes = take(bare.save_land_checkpoint_state());

    set_records(rules, {{"Noon_Clear", 0, ""}, {"Noon_Rain", 1, "RAIN_RANDOM"}, {"Cinematic", 0, ""}, {"Nighttime_Snow", 2, "SNOW_RANDOM"}});
    rules.land.weather = {mixed()};
    std::set<std::uint32_t> seen;
    for (std::uint64_t seed = 0; seed < 40; ++seed) {
        const auto session = take(TacticalSession::create(setup(seed), rules));
        const auto drawn = session.land_light();
        seen.insert(drawn);
        expect(session.land_weather().has_value() == (drawn == 1), "WLEN-02: the weather is the drawn light's own");
        expect(session.rng_state() == seed, "the draw leaves the battle's own stream alone");
    }
    expect(seen == std::set<std::uint32_t>{0, 1, 3}, "battles differ and never start in Cinematic");

    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        platform::ThreadWorkerAdapter forward(workers);
        test_support::ReverseOrderExecutor backward(workers);
        const auto& executor = reverse ? static_cast<const sim::PartitionExecutor&>(backward) : forward;
        const auto input = setup(9);
        auto session = take(TacticalSession::create(input, rules));
        const auto drawn = session.land_light();
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 40; ++tick) {
            hashes.push_back(take(session.step(executor)).state_sha256);
            if (tick != 20) continue;
            const auto identities = checkpoint::tactical_identities(input.content_identity);
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(input), identities));
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities,
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, rules); }, executor));
            expect(loaded.session.canonical_state_bytes() == session.canonical_state_bytes(), "a restored battle has the same state");
            session = std::move(loaded.session);
        }
        expect(session.land_light() == drawn, "the record stays for the battle");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "1/2/4/8 workers and reverse order agree");
    }

    // The tail holds the weather and its stream; the record itself is the saved light (light_contracts).
    auto session = take(TacticalSession::create(setup(9), rules));
    const auto bytes = take(session.save_land_checkpoint_state());
    constexpr std::size_t tail = 8 + 1 + 4 + 1 + 8 + 8 + 1 + 8 + 8; // stream, weather
    expect(bytes.size() == plain_bytes.size() + tail, "a map without records saves no weather");

    auto uneven = rules;
    uneven.land.lights.pop_back();
    expect(!TacticalSession::create(setup(9), uneven), "a light for every environment record, or the battle is refused");
}

void timeline() {
    const auto scenario = mixed();
    LandWeatherState state;
    std::uint64_t stream = land_environment_stream(3);
    expect(!service_land_weather(state, nullptr, stream) && state == LandWeatherState{} && stream == land_environment_stream(3),
        "no scenario means no weather and no draw");
    expect(!force_land_weather(state, &scenario, stream) && !state.loaded, "nothing to force before the weather runs");

    const auto seconds = [](std::uint64_t frames) { return Fixed::from_ratio(static_cast<std::int64_t>(frames), 30).value(); };
    const auto half = tenths(5);
    std::uint64_t holds[4]{}, eases[4]{};
    std::set<std::int64_t> lengths;
    bool blended = false, unblended = false;
    expect(!service_land_weather(state, &scenario, stream) && state.loaded && state.pattern == 0 && !state.easing,
        "the first frame loads the first pattern; clear after clear is no change");
    for (int frame = 0; frame < 30 * 60 * 10; ++frame) {
        const auto before = state;
        const auto& from = scenario.patterns[before.pattern];
        const auto next = (before.pattern + 1) % 4;
        const auto& to = scenario.patterns[next];
        const bool notified = service_land_weather(state, &scenario, stream);
        expect(notified == (state.changes != before.changes), "every notification is counted");
        if (!before.easing) {
            expect(before.intensity == from.intensity && before.type == from.type, "a held pattern keeps its own values");
            expect(before.timer >= Fixed::from_raw(from.duration.raw() * 3 / 10) && before.timer <= from.duration,
                "a hold lasts three tenths of the duration to all of it");
            expect(state.easing == (seconds(before.elapsed + 1) >= before.timer), "the hold ends when its timer has run");
            expect(!notified, "the start of an ease is no change");
            if (state.easing) { ++holds[before.pattern]; lengths.insert(before.timer.raw()); }
            continue;
        }
        expect(before.timer >= Fixed::from_raw(from.ease_out.raw() * 3 / 10) && before.timer <= from.ease_out,
            "an ease lasts three tenths of its duration to all of it");
        const auto view = land_weather_view(before, &scenario);
        if (before.pattern == 1 && before.elapsed) {
            const auto low = std::min(*from.lightning, *to.lightning), high = std::max(*from.lightning, *to.lightning);
            expect(view.lightning && *view.lightning > low && *view.lightning < high, "lightning blends between two patterns");
            expect(!view.fog_alpha, "a value the pattern does not author is not made up");
            blended = true;
        }
        if (before.pattern == 2) { expect(view.fog_alpha == from.fog_alpha, "a value only one pattern authors is held"); unblended = true; }
        const bool done = seconds(before.elapsed + 1) >= before.timer;
        if (done) {
            ++eases[before.pattern];
            expect(state.pattern == next && !state.easing && state.type == to.type && state.intensity == to.intensity,
                "the ease ends in the next pattern, after the last in the first");
            const bool crossed = (before.intensity > half) != (to.intensity > half);
            expect(notified == (crossed || to.type != from.type), "the load notifies on a new type, the last ease frame on the gate");
        } else {
            expect(state.type == from.type, "the type changes with the pattern, not during the ease");
            const auto low = std::min(before.intensity, to.intensity), high = std::max(before.intensity, to.intensity);
            expect(state.intensity >= low && state.intensity <= high, "the strength moves towards the next pattern");
            expect(notified == ((before.intensity > half) != (state.intensity > half)), "only crossing one half notifies during an ease");
        }
    }
    expect(std::all_of(std::begin(holds), std::end(holds), [](auto count) { return count > 10; })
        && std::all_of(std::begin(eases), std::end(eases), [](auto count) { return count > 10; }), "every pattern had its turns");
    expect(lengths.size() > 40 && blended && unblended, "the timers are random");

    // The gate: at one half it is closed (WLEN-11).
    LandWeatherScenario edge{"Edge", "", {pattern(LandWeatherType::rain, 8, 1, 1), pattern(LandWeatherType::rain, 5, 1, 1)}};
    LandWeatherState gate;
    expect(service_land_weather(gate, &edge, stream), "rain after no weather is a change");
    std::uint64_t opened{}, closed{};
    for (int frame = 0; frame < 3000; ++frame) {
        const bool open = gate.intensity > half;
        if (service_land_weather(gate, &edge, stream)) ++(open ? closed : opened);
    }
    expect(opened > 10 && closed > 10 && opened + 1 >= closed && closed + 1 >= opened, "the gate closes at one half and opens above it");

    // WLEN-13: no ease; a new strength of the same type is not a notification, a new type is.
    LandWeatherState forced;
    service_land_weather(forced, &scenario, stream);
    expect(force_land_weather(forced, &scenario, stream) && forced.pattern == 1 && !forced.easing && forced.elapsed == 0, "to rain");
    expect(!force_land_weather(forced, &scenario, stream) && forced.pattern == 2 && forced.intensity == tenths(8), "to heavier rain");
    LandWeatherScenario constant{"Constant", "", {pattern(LandWeatherType::snow, 10, 500, 0)}};
    LandWeatherState still;
    expect(service_land_weather(still, &constant, stream), "snow begins");
    for (int frame = 0; frame < 30 * 1100; ++frame) expect(!service_land_weather(still, &constant, stream)
        && still.intensity == whole(1) && still.pattern == 0, "a one-pattern scenario loads itself again");

    auto broken = scenario;
    broken.patterns[0].intensity = whole(2);
    expect(!validate_land_weather({&broken, 1}), "a strength above one is refused");
    broken.patterns.clear();
    expect(!validate_land_weather({&broken, 1}), "a scenario needs patterns");
}

void weather_data() {
    const auto node = [](std::string name, std::string text = {}, std::vector<data::XmlNode> children = {}, std::string id = {}) {
        data::XmlNode result;
        result.name = name; result.raw_text = std::move(text); result.children = std::move(children);
        if (!id.empty()) { result.attributes.emplace_back(); result.attributes.back().name = "Name"; result.attributes.back().value = id; }
        return result;
    };
    const auto phase = [&](std::string type, std::string strength, std::string duration, std::string ease) {
        std::vector<data::XmlNode> fields{node("Emitter_Intensity", strength), node("Lightning_Intensity", "0.5")};
        if (!duration.empty()) fields.push_back(node("Duration", duration));
        if (!ease.empty()) fields.push_back(node("Ease_Out_Duration", ease));
        return node("Phase", "", std::move(fields), type);
    };
    const auto root = node("Weather", "", {
        node("Weather_Scenario", "", {phase("CLEAR", " 0.0 ", "60.0", "10.0"), phase("rain", "0.75", "30", "5"), phase("FOG", "1", "9", "")}, "Rain_Random"),
        node("Weather_Scenario", "", {phase("SNOW", "1.0", "", "5")}, "Snow_Broken"),
        node("Weather_Scenario", "", {phase("SNOW", "1.0", "500", "5")}, "Unused")});
    const std::vector<LandEnvironment> records{{"A", 1, "RAIN_RANDOM"}, {"B", 2, "SNOW_BROKEN"}, {"C", 0, ""}, {"D", 0, "GONE"}};
    std::vector<std::string> notes;
    const auto read = skirmish::read_land_weather(root, records, notes);
    expect(read.size() == 1 && read[0].name == "Rain_Random" && read[0].patterns.size() == 3, "only named, usable scenarios are read");
    if (read.size() == 1 && read[0].patterns.size() == 3) {
        const auto& rows = read[0].patterns;
        expect(rows[0].type == LandWeatherType::clear && rows[0].duration == whole(60) && rows[0].ease_out == whole(10)
            && rows[0].lightning == tenths(5) && !rows[0].fog_alpha, "a phase's fields are read");
        expect(rows[1].type == LandWeatherType::rain && rows[2].type == LandWeatherType::clear, "an unknown type is clear weather");
    }
    expect(notes.size() == 3, "the broken and the missing scenario and the stand-in are reported");
    expect(land_weather_scenario(read, records[0]) == read.data() && !land_weather_scenario(read, records[1])
        && !land_weather_scenario(read, records[2]), "an environment finds its scenario by name");
}

void weather_modifiers() {
    const auto node = [](std::string name, std::string text, std::string id, std::vector<data::XmlNode> children = {}) {
        data::XmlNode result;
        result.name = name; result.raw_text = std::move(text); result.children = std::move(children);
        result.attributes.emplace_back(); result.attributes.back().name = "name"; result.attributes.back().value = id;
        return result;
    };
    const auto root = node("WeatherModifies", "", "", {
        node("WeatherModifier", "", "Snow", {node("Sight_Range_Modifier", "0.5", "Default"), node("Sight_Range_Modifier", " 0.4f ", "Infantry"),
            node("Sight_Range_Modifier", "0.9", "Infantry"), node("Sight_Range_Modifier", "0.0001", "Walker"),
            node("Speed_Modifier", "0.1", "Default"), node("Weapon_Accuracy_Modifier", "-3", "ROCKET"), node("Weapon_Accuracy_Modifier", "5000", "Laser")}),
        node("WeatherModifier", "", "Fog", {node("Sight_Range_Modifier", "0.1", "Default")}),
        node("WeatherModifier", "", "RAIN", {node("Weapon_Accuracy_Modifier", "0.5", "Default")})});
    std::vector<std::string> notes;
    const auto tables = skirmish::read_land_weather_modifiers(root, notes);
    constexpr auto snow = static_cast<std::size_t>(LandWeatherType::snow), rain = static_cast<std::size_t>(LandWeatherType::rain);
    expect(notes.size() == 3, "an unknown weather, a repeated entry and an unusable number are reported");
    expect(tables.sight[snow].size() == 3 && tables.accuracy[snow].size() == 1 && tables.accuracy[rain].size() == 1, "the entries are read");

    std::vector<SensorProfile> sensors(4);
    for (std::size_t i = 0; i < sensors.size(); ++i) sensors[i].type_id = i + 1;
    const auto effects = skirmish::land_weather_effects(tables, sensors, {{1, "infantry"}, {2, "Walker"}, {3, "Speeder"}, {9, "Infantry"}});
    expect(effects.sight.size() == 3 && effects.sight[0].type == 1 && std::abs(effects.sight[0].factors[snow].raw() - tenths(4).raw()) <= 1,
        "a type reads its own category");
    expect(effects.sight.size() == 3 && effects.sight[1].type == 3 && effects.sight[1].factors[snow] == tenths(5)
        && effects.sight[2].type == 4 && effects.sight[2].factors[snow] == tenths(5) && effects.sight[2].factors[rain] == whole(1),
        "a category without an entry and a type without a category read Default, then one");
    const auto accuracy = [&](ShotCategory shot, std::size_t weather) { return effects.accuracy[static_cast<std::size_t>(shot)][weather]; };
    expect(accuracy(ShotCategory::rocket, snow) == whole(-3) && accuracy(ShotCategory::laser, snow) == whole(1)
        && accuracy(ShotCategory::light_saber, rain) == tenths(5), "accuracy is read by projectile category");
    expect(static_cast<bool>(validate_land_weather_effects(effects)) && LandWeatherEffects{}.none() && !effects.none(), "the rows are valid");

    LandWeatherState state;
    expect(!land_weather_in_force(state), "no weather runs");
    state.loaded = true; state.type = LandWeatherType::snow; state.intensity = tenths(5);
    expect(!land_weather_in_force(state), "one half does not open the gate");
    state.intensity = Fixed::from_raw(tenths(5).raw() + 1);
    expect(land_weather_in_force(state) == LandWeatherType::snow, "above one half it is open");
}

void weather_session() {
    auto rules = content();
    rules.land.environments = {{"Noon_Rain", 1, "RAIN_RANDOM"}};
    rules.land.weather = {mixed()};
    const auto input = setup(21);
    const auto identities = checkpoint::tactical_identities(input.content_identity);
    std::vector<std::string> reference;
    std::optional<TacticalReplay> recorded;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        platform::ThreadWorkerAdapter forward(workers);
        test_support::ReverseOrderExecutor backward(workers);
        const auto& executor = reverse ? static_cast<const sim::PartitionExecutor&>(backward) : forward;
        auto session = take(TacticalSession::create(input, rules));
        LandWeatherState expected;
        std::uint64_t stream = land_environment_stream(input.seed);
        std::vector<std::string> hashes;
        int restored = 0;
        for (int tick = 0; tick < 700; ++tick) {
            if (tick == 100) {
                auto command = session.submit({{100, 1, 1}, {}, ScriptForceWeatherPayload{}});
                expect(static_cast<bool>(command), "the script's order is taken");
                force_land_weather(expected, &rules.land.weather[0], stream);
            }
            service_land_weather(expected, &rules.land.weather[0], stream);
            hashes.push_back(take(session.step(executor)).state_sha256);
            const auto shown = session.land_weather();
            const auto wanted = land_weather_view(expected, &rules.land.weather[0]);
            expect(shown && shown->type == wanted.type && shown->intensity == wanted.intensity && shown->lightning == wanted.lightning,
                "one weather frame per logical frame");
            // Save in the middle of an ease: the restored battle goes on from the same strength.
            if (!expected.easing || expected.elapsed != 5 || restored > 2) continue;
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(input), identities));
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities,
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, rules); }, executor));
            expect(loaded.session.canonical_state_bytes() == session.canonical_state_bytes(), "a restored battle has the same weather");
            session = std::move(loaded.session);
            ++restored;
        }
        expect(restored == 3, "the battle was saved during three eases");
        if (reference.empty()) { reference = hashes; recorded = session.record(); }
        expect(hashes == reference, "1/2/4/8 workers and reverse order agree on the weather");
    }
    auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(*recorded)))), rules));
    std::string last;
    for (int tick = 0; tick < 700; ++tick) last = take(replay.step(sim::InlineExecutor{})).state_sha256;
    expect(last == reference.back(), "a replay with a forced change ends in the same state");

    auto bytes = take(replay.save_land_checkpoint_state());
    auto fresh = take(TacticalSession::create(input, rules));
    bytes[bytes.size() - 38] = 9; // the pattern index
    expect(!fresh.load_land_checkpoint_state(bytes), "a pattern the scenario does not have is refused");

    auto space = setup(1);
    space.domain = BattleDomain::space;
    TacticalContent none;
    auto battle = take(TacticalSession::create(space, none));
    expect(!battle.submit({{0, 1, 1}, {}, ScriptForceWeatherPayload{}}), "a space battle has no weather to change");
}
} // namespace

int main() {
    try { map_records(); session_state(); timeline(); weather_data(); weather_modifiers(); weather_session(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return checks.finish();
}
