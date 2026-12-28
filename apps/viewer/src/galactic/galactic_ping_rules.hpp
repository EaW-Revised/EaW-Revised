#pragma once

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"

#include <cmath>
#include <array>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eawr::viewer::galactic {

[[nodiscard]] inline std::string galactic_ping_sound(const data::Catalog& catalog, std::string_view faction_name) {
    const auto faction = catalog.resolve(faction_name, data::Category::faction);
    if (!faction) return {};
    const auto* mapping = faction.value().value("Multiplayer_Beacon_Type");
    if (!mapping) return {};
    data::tag_trace::used(mapping->value);
    const auto beacon = catalog.resolve(core::trim_view(mapping->value.raw_text, core::xml_whitespace), data::Category::game_object);
    if (!beacon) return {};
    const auto* sound = beacon.value().value("SFXEvent_Beacon_Placed");
    if (!sound) return {};
    data::tag_trace::used(sound->value);
    return std::string(core::trim_view(sound->value.raw_text, core::xml_whitespace));
}

// Resolve through the active faction and its beacon type, including inherited mod values.
[[nodiscard]] inline std::optional<double> galactic_ping_lifetime(const data::Catalog& catalog,
                                                                   std::string_view faction_name) {
    const auto faction = catalog.resolve(faction_name, data::Category::faction);
    if (!faction) return std::nullopt;
    const auto* mapping = faction.value().value("Multiplayer_Beacon_Type");
    if (!mapping) return std::nullopt;
    data::tag_trace::used(mapping->value);
    const auto type = core::trim_view(mapping->value.raw_text, core::xml_whitespace);
    if (type.empty()) return std::nullopt;
    const auto beacon = catalog.resolve(type, data::Category::game_object);
    if (!beacon) return std::nullopt;
    const auto* lifetime = beacon.value().value("Beacon_Lifetime_In_Secs");
    if (!lifetime) return std::nullopt;
    data::tag_trace::used(lifetime->value);
    const auto text = core::trim_view(lifetime->value.raw_text, core::xml_whitespace);
    double seconds{};
    const auto [end, error] = core::from_chars(text.data(), text.data() + text.size(), seconds);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()
        || !std::isfinite(seconds) || seconds <= 0.0) return std::nullopt;
    return seconds;
}

// Presentation-only admission. The delay and lifetime are resolved from the active data set.
struct GalacticPingGate {
    std::optional<double> delay_seconds;
    double next_arm_seconds{};
    bool armed{};

    [[nodiscard]] bool arm(double now_seconds) noexcept {
        if (!delay_seconds || !std::isfinite(now_seconds) || !std::isfinite(*delay_seconds) || *delay_seconds < 0.0
            || !std::isfinite(now_seconds + *delay_seconds) || now_seconds < next_arm_seconds || armed) return false;
        armed = true;
        next_arm_seconds = now_seconds + *delay_seconds;
        return true;
    }
    void cancel() noexcept { if (armed) { armed = false; next_arm_seconds = 0.0; } }
    void cancel_by_control() noexcept { cancel(); }
    [[nodiscard]] bool place() noexcept {
        if (!armed) return false;
        armed = false;
        return true;
    }
};

enum class GalacticPingTarget { planet, hyperlane, fleet };

struct KnownPingObject {
    std::uint64_t id{};
    std::array<double, 3> position{};
};

// The caller passes planet locations known to the map and only fleet identities disclosed to this observer.
// A moving fleet is resolved anew on every frame; its sampled network position is never used as a fallback.
[[nodiscard]] inline std::optional<std::array<double, 3>> ping_position(GalacticPingTarget target,
    std::uint64_t id, std::array<double, 3> lane_point, bool lane_visible,
    std::span<const KnownPingObject> planets, std::span<const KnownPingObject> visible_fleets) noexcept {
    if (target == GalacticPingTarget::hyperlane) {
        if (!lane_visible || !std::all_of(lane_point.begin(), lane_point.end(), [](double v) { return std::isfinite(v); }))
            return std::nullopt;
        return lane_point;
    }
    const auto objects = target == GalacticPingTarget::planet ? planets : visible_fleets;
    const auto found = std::find_if(objects.begin(), objects.end(), [id](const auto& item) { return id && item.id == id; });
    if (found == objects.end() || !std::all_of(found->position.begin(), found->position.end(),
                                               [](double v) { return std::isfinite(v); })) return std::nullopt;
    return found->position;
}

// Project choice: pick within 12 reference pixels of a visible hyperlane (see galactic-paths.md).
inline constexpr double ping_route_pick_radius = 12.0;
inline constexpr double ping_fleet_pick_radius = 16.0;
inline constexpr double ping_marker_radius = 18.0, ping_marker_outline = 2.0;
inline constexpr double ping_label_marker_radius = 4.0;
inline constexpr double ping_radar_radius = 10.0;
inline constexpr int ping_marker_segments = 24;
inline constexpr int ping_radar_z_index = 10;
struct PingRouteProjection {
    std::uint64_t id{};
    std::array<double, 2> a{}, b{};
    double a_depth{}, b_depth{};
    std::array<double, 3> a_world{}, b_world{};
};
struct PickedPingRoute { std::uint64_t id{}; std::array<double, 3> point{}; };

// Routes are supplied only after the caller applies the normal map visibility and layer rules.
[[nodiscard]] inline std::optional<PickedPingRoute> pick_ping_route(std::span<const PingRouteProjection> routes,
    std::array<double, 2> cursor, double ui_scale = 1.0) noexcept {
    if (!std::isfinite(cursor[0]) || !std::isfinite(cursor[1]) || !std::isfinite(ui_scale) || ui_scale <= 0.0)
        return std::nullopt;
    auto distance = ping_route_pick_radius * ui_scale;
    distance *= distance;
    std::optional<PickedPingRoute> best;
    for (const auto& route : routes) {
        if (!route.id || !std::isfinite(route.a_depth) || !std::isfinite(route.b_depth)
            || route.a_depth <= 0.0 || route.b_depth <= 0.0) continue;
        const auto dx = route.b[0] - route.a[0], dy = route.b[1] - route.a[1];
        const auto length = dx * dx + dy * dy;
        if (!(length > 0.0) || !std::isfinite(length)) continue;
        const auto t = std::clamp(((cursor[0] - route.a[0]) * dx + (cursor[1] - route.a[1]) * dy) / length, 0.0, 1.0);
        const auto x = cursor[0] - (route.a[0] + t * dx), y = cursor[1] - (route.a[1] + t * dy);
        const auto d = x * x + y * y;
        if (!(d < distance)) continue;
        // Screen interpolation is perspective-distorted; recover the parameter in world space.
        const auto world_t = t * route.a_depth / ((1.0 - t) * route.b_depth + t * route.a_depth);
        PickedPingRoute picked{route.id, {}};
        bool finite = true;
        for (std::size_t i = 0; i < picked.point.size(); ++i) {
            picked.point[i] = route.a_world[i] + world_t * (route.b_world[i] - route.a_world[i]);
            finite = finite && std::isfinite(picked.point[i]);
        }
        if (finite) { best = picked; distance = d; }
    }
    return best;
}

// A planet's map position is known even before discovery; fleets must be visible now.
[[nodiscard]] inline bool ping_target_visible(GalacticPingTarget target, bool exists, bool fleet_visible) noexcept {
    return exists && (target != GalacticPingTarget::fleet || fleet_visible);
}

[[nodiscard]] inline bool ping_audience_visible(bool sender_spectator, bool viewer_spectator,
                                                 bool same_seat, bool allied) noexcept {
    if (sender_spectator || viewer_spectator) return sender_spectator && viewer_spectator;
    return same_seat || allied;
}

[[nodiscard]] inline bool ping_alive(double placed_seconds, double lifetime_seconds, double now_seconds) noexcept {
    return std::isfinite(placed_seconds) && std::isfinite(lifetime_seconds) && std::isfinite(now_seconds)
        && lifetime_seconds > 0.0 && now_seconds >= placed_seconds && now_seconds - placed_seconds < lifetime_seconds;
}

} // namespace eawr::viewer::galactic
