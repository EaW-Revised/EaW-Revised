#pragma once

// The map cloud layer: the moving cloud shadows of a land map (docs/behaviour/map-cloud-layer.md MCL-01..12, R-WX-02).
// Presentation-only float arithmetic; vectors are in the TED source basis (X right, Y forward, Z up).

#include "eawr/assets/effect.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace eawr::presentation::lighting {

// The environment record's cloud minis and their defaults (R-WX-02).
inline constexpr std::uint32_t cloud_scale_mini = 0x2dU;
inline constexpr std::uint32_t cloud_speed_mini = 0x2eU;
inline constexpr float default_cloud_scale = 500.0F;
inline constexpr float default_cloud_speed = 30.0F;
inline constexpr std::string_view default_cloud_texture = "W_Clouds00";

struct CloudLayer final {
    std::string texture; // declared name; empty when the record authors an empty one
    float scale{default_cloud_scale};
    float speed{default_cloud_speed};
    float heading_degrees{};
    std::array<double, 2> origin{}; // where the layer stood at second 0 of its clock: 0 at the start of a battle
};

[[nodiscard]] CloudLayer environment_cloud_layer(const assets::EnvironmentDescriptor& environment);

// MCL-02: u = dot(u.xyz, position) + u.w, and v alike.
struct CloudCoordinates final {
    std::array<float, 4> u{};
    std::array<float, 4> v{};
    friend constexpr bool operator==(const CloudCoordinates&, const CloudCoordinates&) noexcept = default;
};

// MCL-12: where the layer stands after `seconds` of its clock. It drifts along the heading at its speed and repeats every
// `scale` units; the offsets are reduced to 0..1, which the repeating texture does not show. A layer whose scale is zero or
// not finite has no coordinates.
[[nodiscard]] CloudCoordinates cloud_coordinates(const CloudLayer& layer, float seconds) noexcept;

// MCL-11: `next` takes over from `current` at `seconds` of the same clock: another velocity and size, the same place.
[[nodiscard]] CloudLayer continued(CloudLayer next, const CloudLayer& current, float seconds) noexcept;

// Whether any program of the effect takes the scene's cloud coordinates (MCL-08). Every effect file declares the inputs, so
// the parameter list alone says nothing.
[[nodiscard]] bool effect_reads_clouds(const assets::EffectView& effect);

// Which of the adapters that can draw the cloud layer do so, read from the effect files the chain mounts.
class EffectCloudReaders final {
public:
    [[nodiscard]] static EffectCloudReaders read(const vfs::Vfs& filesystem);

    // By program name, with or without extension or folder, any case. A file that is missing or cannot be read behaves
    // like the original's own (MCL-01).
    [[nodiscard]] bool reads(std::string_view program) const;

private:
    std::map<std::string, bool, std::less<>> readers_;
};

} // namespace eawr::presentation::lighting
