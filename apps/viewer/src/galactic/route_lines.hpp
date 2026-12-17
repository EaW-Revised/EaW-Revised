#pragma once

#include <algorithm>
#include "scene_content.hpp"
#include "eawr/data/xml.hpp"

namespace eawr::viewer::galactic {

enum class RouteType : std::uint8_t { neutral, enemy, ally, good, evil, corrupt };
[[nodiscard]] std::string_view to_string(RouteType type) noexcept;

struct LineColour final {
    float r{0.5F}, g{0.5F}, b{0.5F}, a{1.0F};
    friend constexpr bool operator==(const LineColour&, const LineColour&) noexcept = default;
};
struct LineStyle final {
    LineColour out, in;
    float width{};
    std::string render_mode{"ADDITIVE"};
    // Descriptor defaults verified by WGP-12 / U-04 boundary research.
    std::string texture{"W_galaxy_line_alpha.tga"};
    std::string spark_texture{"w_galaxy_dot.tga"};
};
struct RouteStyles final {
    std::map<std::string, std::array<LineStyle, 6>> named;
    std::string good_faction, evil_faction, corrupt_faction;
    std::string fleet_texture, band_texture;
    std::vector<std::string> diagnostics;
};
[[nodiscard]] RouteStyles parse_route_styles(const data::XmlNode& root);
[[nodiscard]] core::Result<RouteStyles> load_route_styles(const vfs::Vfs& filesystem);

// Relations are supplied by the observer adapter; seats never stand in for owners.
struct RouteOwners final {
    std::optional<PlayerId> a, b;
    bool a_neutral{}, b_neutral{}, enemies{}, allied_to_local{};
    std::string a_faction, b_faction;
};
[[nodiscard]] RouteType route_type(const RouteOwners& owners, bool red_green,
                                  std::string_view good, std::string_view evil);

class RouteLine final {
public:
    explicit RouteLine(std::array<LineStyle, 6> styles) : styles_(std::move(styles)) {}
    void recreate(RouteType type);
    bool set_type(RouteType type);
    bool set_zoom(float zoom);
    [[nodiscard]] RouteType type() const noexcept { return type_; }
    [[nodiscard]] float zoom() const noexcept { return zoom_; }
    [[nodiscard]] LineColour colour() const noexcept { return colour_; }
    [[nodiscard]] const LineStyle& style() const noexcept { return styles_[static_cast<std::size_t>(type_)]; }
    [[nodiscard]] bool sparks() const noexcept { return sparks_; }
    [[nodiscard]] bool visible() const noexcept { return current_; }
private:
    std::array<LineStyle, 6> styles_;
    RouteType type_{RouteType::neutral};
    float zoom_{};
    LineColour colour_;
    bool current_{}, sparks_{};
};

inline constexpr std::array<float, 8> route_spark_positions{0.15F, 0.4F, 0.55F, 0.89F, -0.45F, -0.7F, -0.5F, -0.89F};
inline constexpr int route_spark_frames = 50;
inline constexpr float route_spark_size = 3.5F;
inline constexpr float route_spark_rate = 10.0F;
inline constexpr float route_spark_colour_scale = 0.7F;
// WGP-14: the logic rate at which the planets' service passes run (code). Glints step on this clock, never per drawn frame.
inline constexpr double route_spark_logic_rate = 30.0;
// WGP-213: both ends of a lane are lifted this far along source +Z above their planet's position.
inline constexpr float route_lane_lift = 2.0F;
// WGP-214: a lane and each of its glints add their colour this many times to what is behind them.
inline constexpr int route_lane_draws = 2;
[[nodiscard]] constexpr Vec3 route_lane_end(Vec3 planet) noexcept { return {planet.x, planet.y, planet.z + route_lane_lift}; }
[[nodiscard]] float spark_position(float signed_position, std::uint64_t services) noexcept;
// One route has one line, put in the line list of each endpoint planet; every listing planet's service pass advances
// every spark of the line one frame. A line's step count per update is therefore the number of its endpoint planets
// that exist (and so list it), read from the galaxy data, not a constant.
[[nodiscard]] constexpr std::uint64_t spark_services_per_update(bool from_lists_line, bool to_lists_line) noexcept {
    return (from_lists_line ? 1U : 0U) + (to_lists_line ? 1U : 0U);
}
template <class Planets>
[[nodiscard]] std::uint64_t route_line_listings(const Planets& planets, std::uint64_t from, std::uint64_t to) noexcept {
    const auto lists = [&](std::uint64_t id) {
        return std::any_of(planets.begin(), planets.end(), [&](const auto& planet) { return planet.id == id; });
    };
    return spark_services_per_update(lists(from), lists(to));
}
// The logic updates completed at this animation time. The tolerance keeps summed frame deltas (1/30, 1/60, ...) on
// their step; the clock does not move while the map is paused.
[[nodiscard]] constexpr std::uint64_t route_spark_logic_step(double animation_time) noexcept {
    return static_cast<std::uint64_t>(animation_time * route_spark_logic_rate + 1.0e-6);
}
// The production advance of one line's spark counter over the logic updates since the last draw (often none).
[[nodiscard]] constexpr std::uint64_t advance_spark_services(std::uint64_t count, std::uint64_t logic_updates,
                                                            std::uint64_t listings) noexcept {
    return count + logic_updates * listings;
}

struct FleetLine final { Vec3 a, b; Rgb colour; float length{}; };
// WGP-17: extent is the destination model box's X extent, not its pick sphere.
[[nodiscard]] std::optional<FleetLine> fleet_line(Vec3 position, bool has_destination_planet,
    std::optional<Vec3> immediate_destination, Vec3 desired, float destination_extent,
    bool locally_visible, Rgb owner_colour);

// WGM-29: a travelling fleet's model turns to its published facing (the hop
// direction); yaw 0 without a planar component (BP-10). WGM-128's model
// quarter-turn here leads with the model's +Y: the retail capture of a
// travelling fleet (#3071) shows the stock model's arrow tips, authored along
// +Y, leading along the hop. Row-major source-basis affine [r0 r1 r2 t].
[[nodiscard]] std::array<float, 12> fleet_model_transform(Vec3 position, Vec3 facing, float scale) noexcept;

} // namespace eawr::viewer::galactic
