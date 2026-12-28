#include "eawr/presentation/lighting/cloud_layer.hpp"

#include "eawr/presentation/lighting/distance_fog.hpp"
#include "eawr/presentation/lighting/effect_inputs.hpp"
#include "eawr/presentation/lighting/wind.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/vfs/vfs.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <utility>

namespace eawr::presentation::lighting {
namespace {

constexpr float degrees_to_radians = 0.017453292F;

struct Reader final {
    std::string_view name;
    bool original{};       // whether the original's own file reads the clouds (MCL-01)
};
// The effects this renderer has a cloud term for; the mounted file decides whether it is used.
constexpr std::array<Reader, 6> candidates{{{"terrainrenderbump", true}, {"terrainmeshbump", true},
    {"terrainmeshgloss", true}, {"meshalphascroll", false}, {"terrainwater", false}, {"terrainice", false}}};

constexpr std::array<std::string_view, 2> cloud_inputs{"CLOUD_TEX_U", "CLOUD_TEX_V"};

// R-DEC-03: a longer mini is read as its prefix, a shorter or non-finite one keeps the default.
[[nodiscard]] float number_or(const assets::EnvironmentDescriptor& environment, const std::uint32_t id, float value) {
    for (const assets::RawField& field : environment.fields) {
        if (field.id != id || field.bytes.size() < 4U) continue;
        std::uint32_t raw = 0U;
        for (std::size_t index = 0U; index < 4U; ++index)
            raw |= std::to_integer<std::uint32_t>(field.bytes[index]) << (8U * index);
        const float read = std::bit_cast<float>(raw);
        if (std::isfinite(read)) value = read;
    }
    return value;
}

} // namespace

CloudLayer environment_cloud_layer(const assets::EnvironmentDescriptor& environment) {
    return {environment.cloud_texture.value_or(std::string(default_cloud_texture)),
        number_or(environment, cloud_scale_mini, default_cloud_scale),
        number_or(environment, cloud_speed_mini, default_cloud_speed),
        wind::environment_wind(environment).heading_degrees, {}};
}

CloudCoordinates cloud_coordinates(const CloudLayer& layer, const float seconds) noexcept {
    if (!std::isfinite(layer.scale) || layer.scale == 0.0F) return {};
    const float heading = layer.heading_degrees * degrees_to_radians;
    const float per_unit = 1.0F / layer.scale;
    // In double: after hours the drift is thousands of repeats long.
    const auto offset = [&](const float direction, const double origin) {
        const double repeats = (-static_cast<double>(direction) * static_cast<double>(layer.speed)
            * static_cast<double>(seconds) - origin) / static_cast<double>(layer.scale);
        return static_cast<float>(repeats - std::floor(repeats));
    };
    return {{per_unit, 0.0F, 0.0F, offset(std::cos(heading), layer.origin[0])},
        {0.0F, per_unit, 0.0F, offset(std::sin(heading), layer.origin[1])}};
}

CloudLayer continued(CloudLayer next, const CloudLayer& current, const float seconds) noexcept {
    const auto drift = [&](const CloudLayer& layer, const std::size_t axis) {
        const float heading = layer.heading_degrees * degrees_to_radians;
        return static_cast<double>(axis == 0U ? std::cos(heading) : std::sin(heading))
            * static_cast<double>(layer.speed) * static_cast<double>(seconds);
    };
    for (std::size_t axis = 0U; axis < 2U; ++axis) next.origin[axis] = current.origin[axis] + drift(current, axis) - drift(next, axis);
    return next;
}

bool effect_reads_clouds(const assets::EffectView& effect) {
    return effect_takes_input(effect, cloud_inputs);
}

EffectCloudReaders EffectCloudReaders::read(const vfs::Vfs& filesystem) {
    EffectCloudReaders result;
    for (const Reader& candidate : candidates) {
        bool reads = candidate.original;
        if (const auto file = assets::find_compiled_effect(filesystem, candidate.name)) {
            if (const auto bytes = filesystem.open(*file)) {
                assets::Source source;
                source.logical_path = file->canonical_path;
                if (const auto effect = assets::read_compiled_effect(bytes.value(), std::move(source)))
                    reads = effect_reads_clouds(effect.value());
            }
        }
        result.readers_.emplace(fog_program_key(candidate.name), reads);
    }
    return result;
}

bool EffectCloudReaders::reads(const std::string_view program) const {
    const auto found = readers_.find(fog_program_key(program));
    return found != readers_.end() && found->second;
}

} // namespace eawr::presentation::lighting
