#include "planet_effect_defaults.hpp"

#include "eawr/assets/effect.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <span>

namespace eawr::viewer::galactic {

bool samples_anisotropically(const assets::EffectView& effect) {
    // Public effect metadata: the minification filter of a sampler state, and the value that names anisotropic filtering.
    constexpr std::uint32_t min_filter = 170U;
    constexpr std::array<std::byte, 4> anisotropic{std::byte{3}}; // the little-endian word 3
    for (const auto& parameter : effect.parameters) {
        for (const auto& element : effect.values[parameter.value].sampler_elements) {
            for (const std::size_t index : element.states) {
                const auto& state = effect.states[index];
                const auto bytes = effect.values[state.value].bytes;
                if (state.identifier == min_filter && std::ranges::equal(bytes, anisotropic)) return true;
            }
        }
    }
    return false;
}

bool mounted_effect_samples_anisotropically(const vfs::Vfs& filesystem, const std::string_view effect) {
    std::string_view stem = effect.substr(effect.find_last_of("/\\") + 1); // npos + 1 is 0: no folder
    stem = stem.substr(0, stem.find('.'));
    if (stem.empty()) return false;
    const auto file = assets::find_compiled_effect(filesystem, stem);
    if (!file) return false;
    const auto bytes = filesystem.open(*file);
    if (!bytes) return false;
    const auto compiled = assets::read_compiled_effect(bytes.value());
    return compiled && samples_anisotropically(compiled.value());
}

PlanetEffectDefaults mounted_planet_defaults(const vfs::Vfs& filesystem) {
    PlanetEffectDefaults result;
    result.glow_anisotropic = mounted_effect_samples_anisotropically(filesystem, "MeshAdditive.fx");
    const auto file = assets::find_compiled_effect(filesystem, "Planet.fx");
    if (!file) return result;
    const auto bytes = filesystem.open(*file);
    if (!bytes) return result;
    const auto effect = assets::read_compiled_effect(bytes.value());
    if (!effect) return result;
    const auto word = [](const std::span<const std::byte> data, const std::size_t index) {
        std::uint32_t bits = 0;
        for (unsigned i = 0; i < 4; ++i) bits |= std::uint32_t(std::to_integer<unsigned char>(data[index * 4 + i])) << (8U * i);
        const float value = std::bit_cast<float>(bits);
        return std::isfinite(value) ? std::optional<float>{value} : std::nullopt;
    };
    const auto ieq = [](const std::string_view left, const std::string_view right) { return core::iequals(left, right); };
    for (const auto& parameter : effect.value().parameters) {
        const auto& value = effect.value().values[parameter.value];
        const auto& type = effect.value().types[value.type];
        if (type.kind != assets::EffectValueKind::floating || value.initializer) continue;
        if (type.value_class == assets::EffectValueCategory::scalar && value.bytes.size() == 4) {
            if (ieq(type.name, "CloudScrollRate")) result.cloud_scroll_rate = word(value.bytes, 0);
            else if (ieq(type.name, "AtmospherePower")) result.atmosphere_power = word(value.bytes, 0);
        } else if (type.value_class == assets::EffectValueCategory::vector && value.bytes.size() == 16 && ieq(type.name, "Atmosphere")) {
            const auto x = word(value.bytes, 0), y = word(value.bytes, 1), z = word(value.bytes, 2), w = word(value.bytes, 3);
            if (x && y && z && w) result.atmosphere = assets::Vec4f{*x, *y, *z, *w};
        } else if (type.value_class == assets::EffectValueCategory::vector && value.bytes.size() >= 12 && ieq(type.name, "CityColor")) {
            const auto x = word(value.bytes, 0), y = word(value.bytes, 1), z = word(value.bytes, 2);
            if (x && y && z) result.city_color = assets::Vec3f{*x, *y, *z};
        }
    }
    return result;
}

} // namespace eawr::viewer::galactic
