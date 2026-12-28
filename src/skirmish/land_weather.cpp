#include "eawr/skirmish/land_start.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"

#include <algorithm>
#include <array>
#include <utility>

// The weather scenario file of a land battle (docs/behaviour/walks/land-environment.md, WLEN-06 and WLEN-07).
namespace eawr::skirmish {
namespace {
using sim::tactical::LandWeatherPattern;
using sim::tactical::LandWeatherType;

std::string attribute(const data::XmlNode& node, std::string_view name) {
    for (const auto& row : node.attributes) if (core::iequals(row.name, name)) return std::string(core::trim(row.value));
    return {};
}
// WLEN-07: any other name is clear weather, by the data's own comment.
LandWeatherType weather_type(std::string_view name) {
    constexpr std::array<std::pair<std::string_view, LandWeatherType>, 4> names{{{"ASH", LandWeatherType::ash},
        {"RAIN", LandWeatherType::rain}, {"SANDSTORM", LandWeatherType::sandstorm}, {"SNOW", LandWeatherType::snow}}};
    const auto found = std::find_if(names.begin(), names.end(), [&](const auto& row) { return core::iequals(row.first, name); });
    return found == names.end() ? LandWeatherType::clear : found->second;
}
} // namespace

std::vector<sim::tactical::LandWeatherScenario> read_land_weather(const data::XmlNode& root,
    const std::span<const sim::tactical::LandEnvironment> environments, std::vector<std::string>& notes) {
    std::vector<sim::tactical::LandWeatherScenario> result;
    const auto named = [&](std::string_view name) {
        return std::any_of(environments.begin(), environments.end(),
            [&](const auto& row) { return !name.empty() && core::iequals(row.weather_scenario, name); });
    };
    for (const auto& entry : root.children) {
        if (!core::iequals(entry.name, "Weather_Scenario")) continue;
        sim::tactical::LandWeatherScenario scenario;
        scenario.name = attribute(entry, "Name");
        scenario.emitter = attribute(entry, "Emitter_Name");
        if (!named(scenario.name)) continue;
        if (std::any_of(result.begin(), result.end(), [&](const auto& row) { return core::iequals(row.name, scenario.name); })) {
            notes.push_back("weather scenario " + scenario.name + " is authored twice; the first is used");
            continue;
        }
        data::tag_trace::used(entry);
        bool usable = true, stood_in = false;
        for (const auto& phase : entry.children) {
            if (!core::iequals(phase.name, "Phase")) continue;
            data::tag_trace::used(phase);
            LandWeatherPattern pattern;
            pattern.type = weather_type(attribute(phase, "Name"));
            std::optional<sim::math::Fixed> strength, duration, ease;
            for (const auto& field : phase.children) {
                const std::array<std::pair<std::string_view, std::optional<sim::math::Fixed>*>, 5> fields{{
                    {"Emitter_Intensity", &strength}, {"Duration", &duration}, {"Ease_Out_Duration", &ease},
                    {"Lightning_Intensity", &pattern.lightning}, {"Fog_Plane_Interpolation_Alpha", &pattern.fog_alpha}}};
                for (const auto& [tag, target] : fields) {
                    if (!core::iequals(field.name, tag)) continue;
                    data::tag_trace::used(field);
                    if (const auto value = data::retail::float_value(field.raw_text)) *target = value->value;
                }
            }
            if (!strength || !duration) { usable = false; continue; }
            pattern.intensity = *strength;
            pattern.duration = *duration;
            pattern.ease_out = ease.value_or(sim::math::Fixed{}); // U-LEN-03: our stand-in, no cross-fade
            stood_in = stood_in || !ease;
            scenario.patterns.push_back(pattern);
        }
        if (!usable || !sim::tactical::validate_land_weather({&scenario, 1})) {
            notes.push_back("weather scenario " + scenario.name + " has no usable patterns; its environments have no weather");
            continue;
        }
        if (stood_in) notes.push_back("weather scenario " + scenario.name
            + ": a phase authors no Ease_Out_Duration; it changes without a cross-fade (U-LEN-03)");
        result.push_back(std::move(scenario));
    }
    for (const auto& row : environments)
        if (!row.weather_scenario.empty() && std::none_of(root.children.begin(), root.children.end(), [&](const auto& entry) {
                return core::iequals(entry.name, "Weather_Scenario") && core::iequals(attribute(entry, "Name"), row.weather_scenario); }))
            notes.push_back("weather scenario " + row.weather_scenario + " of environment " + row.name + " is not authored; no weather");
    return result;
}

LandWeatherTables read_land_weather_modifiers(const data::XmlNode& root, std::vector<std::string>& notes) {
    LandWeatherTables result;
    constexpr std::array<std::string_view, sim::tactical::land_weather_type_count> types{"CLEAR", "ASH", "RAIN", "SANDSTORM", "SNOW"};
    for (const auto& entry : root.children) {
        if (!core::iequals(entry.name, "WeatherModifier")) continue;
        const auto name = attribute(entry, "Name");
        const auto type = std::find_if(types.begin(), types.end(), [&](const auto known) { return core::iequals(known, name); });
        if (type == types.end()) {
            notes.push_back("weather modifiers for the unknown weather '" + name + "' are not used");
            continue;
        }
        data::tag_trace::used(entry);
        const auto index = static_cast<std::size_t>(type - types.begin());
        for (const auto& field : entry.children) {
            auto* table = core::iequals(field.name, "Sight_Range_Modifier") ? &result.sight[index]
                : core::iequals(field.name, "Weapon_Accuracy_Modifier") ? &result.accuracy[index] : nullptr;
            if (!table) continue;
            data::tag_trace::used(field);
            const auto category = core::to_upper(attribute(field, "Name"));
            const auto value = data::retail::float_value(field.raw_text);
            constexpr auto bound = sim::tactical::max_weather_factor * sim::math::Fixed::scale;
            const auto what = field.name + " " + category + " of " + std::string(*type);
            if (!value || value->value.raw() < -bound || value->value.raw() > bound)
                notes.push_back(what + " is not a usable number; it is left out");
            else if (!table->emplace(category, value->value).second) notes.push_back(what + " is authored twice; the first is used");
        }
    }
    return result;
}

sim::tactical::LandWeatherEffects land_weather_effects(const LandWeatherTables& tables,
    const std::span<const sim::tactical::SensorProfile> sensors, const std::map<sim::tactical::TypeId, std::string>& categories) {
    using sim::math::Fixed;
    // WLEN-15: any other Weather_Category is Default.
    constexpr std::array<std::string_view, 8> known{"INFANTRY", "WALKER", "LARGEWALKER", "SPEEDER", "TRACKED", "HOVER", "WHEELED", "FLYING"};
    constexpr std::array<std::string_view, sim::tactical::shot_category_count> shots{"DEFAULT", "LASER", "MISSILE", "ROCKET",
        "MPTL_ROCKET", "GRENADE", "BOMB", "STATIC_BOMB", "LIGHT_SABER"};
    const auto one = Fixed::from_raw(Fixed::scale);
    const auto lookup = [&](const LandWeatherTables::Table& table, const std::string_view category) {
        auto found = table.find(category);
        if (found == table.end()) found = table.find(std::string_view("DEFAULT"));
        return found == table.end() ? one : found->second;
    };
    sim::tactical::LandWeatherEffects result;
    for (std::size_t weather = 0; weather < sim::tactical::land_weather_type_count; ++weather)
        for (std::size_t shot = 0; shot < shots.size(); ++shot)
            result.accuracy[shot][weather] = lookup(tables.accuracy[weather], shots[shot]);
    for (const auto& sensor : sensors) {
        const auto authored = categories.find(sensor.type_id);
        auto category = authored == categories.end() ? std::string() : core::to_upper(authored->second);
        if (std::find(known.begin(), known.end(), category) == known.end()) category = "DEFAULT";
        sim::tactical::LandWeatherSight row{sensor.type_id};
        for (std::size_t weather = 0; weather < row.factors.size(); ++weather) {
            const auto value = lookup(tables.sight[weather], category);
            // WLEN-18: a modifier at or below 0.0001 is replaced by one.
            row.factors[weather] = value.raw() <= (Fixed::scale + 5000) / 10000 ? one : value;
        }
        if (row.factors != sim::tactical::plain_weather_factors()) result.sight.push_back(std::move(row));
    }
    std::sort(result.sight.begin(), result.sight.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    return result;
}

} // namespace eawr::skirmish
