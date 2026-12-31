#pragma once

#include "eawr/presentation/console/core.hpp"
#include "eawr/sim/tactical/motion.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::console::movement {
using sim::tactical::SpaceMovementRules;
using sim::math::Fixed;

inline constexpr std::array<std::string_view, 13> parts{"reset", "routebox", "parking", "hullfactor", "turnfactor",
    "formation", "groupdodge", "formationturn", "together", "slowturn", "minturnspeed", "scatter", "sides"};
inline constexpr std::array<std::string_view, 4> boxes{"file", "off", "missing_only", "always"};

inline std::string_view range(const std::string_view part) {
    if (part == "hullfactor" || part == "turnfactor") return "0 to 10";
    if (part == "minturnspeed") return "0.05 to 1";
    if (part == "sides") return "0.5 to 1";
    if (part == "scatter") return "1 to 100";
    if (part == "routebox") return "file, off, missing_only or always";
    if (part == "reset") return "no value";
    return "on or off";
}

inline std::vector<Name> choices(const std::string_view part) {
    std::vector<Name> names;
    const auto add = [&](std::string_view word) { names.push_back({std::string(word), std::string(word), names.size()}); };
    if (part.empty()) {
        for (auto word : parts) add(word);
    } else if (part == "routebox") {
        for (auto word : boxes) add(word);
    } else if (range(part) == "on or off" && std::find(parts.begin(), parts.end(), part) != parts.end()) {
        add("on");
        add("off");
    }
    return names;
}

inline std::optional<sim::tactical::TypeId> parse(const std::string_view part, const std::string_view value) {
    if (part == "routebox") {
        const auto mode = std::find(boxes.begin(), boxes.end(), value);
        if (mode != boxes.end()) return static_cast<sim::tactical::TypeId>(mode - boxes.begin());
    } else if (range(part) == "on or off") {
        if (value == "on") return 1;
        if (value == "off") return 0;
    } else if (!value.empty() && value.find_first_not_of("0123456789.") == std::string_view::npos) {
        const auto number = Fixed::from_decimal(value);
        if (number) return static_cast<sim::tactical::TypeId>(number.value().raw());
    }
    return {};
}

// Shortest rounded decimal that parses to the same fixed-point value.
inline std::string decimal(const Fixed value) {
    const auto whole = value.raw() / Fixed::scale;
    const auto fraction = value.raw() % Fixed::scale;
    if (!fraction) return std::to_string(whole);
    std::string text;
    for (std::int64_t scale = 10; scale <= 100000000; scale *= 10) {
        const auto n = (fraction * scale + Fixed::scale / 2) / Fixed::scale;
        text = std::to_string(whole + n / scale) + "." + std::to_string(scale + n % scale).substr(1);
        const auto parsed = Fixed::from_decimal(text);
        if (parsed && parsed.value() == value) break;
    }
    return text;
}

inline std::string listing(const SpaceMovementRules& current, const SpaceMovementRules& initial) {
    const auto values = [](const SpaceMovementRules& r) {
        const auto flag = [](bool enabled) { return enabled ? "on" : "off"; };
        return std::array<std::string, parts.size() - 1>{std::string(boxes[static_cast<std::size_t>(r.route_box)]),
            flag(r.parking_room), decimal(r.parking_hull_factor), decimal(r.parking_turning_factor),
            flag(r.keep_formation), flag(!r.no_group_dodging), flag(r.formation_turns), flag(r.arrive_together),
            flag(r.slow_only_while_turning), decimal(r.minimum_turning_speed), decimal(r.scatter_factor), decimal(r.sides)};
    };
    const auto now = values(current);
    const auto start = values(initial);
    std::string text;
    for (std::size_t i = 0; i < now.size(); ++i) {
        if (i) text += '\n';
        text += parts[i + 1];
        text += " " + now[i];
        if (now[i] != start[i]) text += " *";
    }
    return text;
}
} // namespace eawr::presentation::console::movement
