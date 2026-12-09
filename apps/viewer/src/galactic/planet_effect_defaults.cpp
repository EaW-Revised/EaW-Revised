#include "planet_effect_defaults.hpp"

#include "eawr/assets/effect.hpp"
#include "eawr/core/text.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <span>

namespace eawr::viewer::galactic {

PlanetEffectDefaults mounted_planet_defaults(const vfs::Vfs& filesystem) {
    PlanetEffectDefaults result;
    const auto bytes = filesystem.open("data/art/shaders/planet.fxo");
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
        }
    }
    return result;
}

} // namespace eawr::viewer::galactic
