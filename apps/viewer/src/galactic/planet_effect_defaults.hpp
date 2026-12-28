#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/effect.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// The mounted planet effect's declared defaults for the material fields a model may omit (what the effect itself uses when
// the model does not set the field). Absent = the effect declares no readable default.
struct PlanetEffectDefaults final {
    std::optional<float> cloud_scroll_rate;
    std::optional<float> atmosphere_power;
    std::optional<assets::Vec4f> atmosphere;
    // MT-07 (legacy #10103): the mounted MeshAdditive effect samples anisotropically, so the planets' sunlight glows do.
    bool glow_anisotropic{};
    std::optional<assets::Vec3f> city_color{};
    // CEM-12: the mounted content these values are from; it says which program a surface's effect really is
    // (scene::mounted_effect_alias). Absent = every effect is what its name says.
    const vfs::Vfs* mounted{};
};

// Whether a compiled effect declares anisotropic minification on a sampler.
[[nodiscard]] bool samples_anisotropically(const assets::EffectView& effect);

// MT-09 (legacy #6779): the same question for the compiled effect a surface names ("MeshAdditive2x.fxo" or ".fx"), read from the
// mounted content. An effect without a readable compiled file does not.
[[nodiscard]] bool mounted_effect_samples_anisotropically(const vfs::Vfs& filesystem, std::string_view effect);

// MT-09: turns the mipmapped sampler hints of a shader program into anisotropic ones; the level stays the render profile's.
inline void request_anisotropic_sampling(std::string& program) {
    constexpr std::string_view from = "filter_linear_mipmap,", to = "filter_linear_mipmap_anisotropic,";
    for (std::size_t at = program.find(from); at != std::string::npos; at = program.find(from, at + to.size()))
        program.replace(at, from.size(), to);
}

// Reads data/art/shaders/planet.fxo (an unreadable effect gives no planet defaults) and meshadditive.fxo.
[[nodiscard]] PlanetEffectDefaults mounted_planet_defaults(const vfs::Vfs& filesystem);

// GPR-01 (legacy #9964): which atmosphere inputs a planned planet material binds. The rim factor is
// 2 * Atmosphere.a * pow(1 - n.v, AtmospherePower): an Atmosphere with no AtmospherePower would be pow(x, 0) = 1 over the WHOLE
// disc, a glowing planet. So the two are bound together or not at all: the model's own value wins, the mounted effect's default
// fills a gap, and when the power ends up unbound the Atmosphere is left unbound too (no rim).
struct AtmosphereBindPlan final {
    bool bind_default_atmosphere{};
    bool bind_default_power{};
    bool drop_model_atmosphere{};
};
[[nodiscard]] constexpr AtmosphereBindPlan plan_atmosphere_bindings(const bool model_atmosphere, const bool model_power,
                                                                    const PlanetEffectDefaults& defaults) noexcept {
    AtmosphereBindPlan plan;
    const bool power = model_power || defaults.atmosphere_power.has_value();
    plan.bind_default_power = !model_power && power;
    if (!power) {
        plan.drop_model_atmosphere = model_atmosphere;
        return plan;
    }
    plan.bind_default_atmosphere = !model_atmosphere && defaults.atmosphere.has_value();
    return plan;
}

// Applies that plan to a planned planet material (galaxy map; the battle planets go through bind_battle_planet).
inline void bind_planet_atmosphere(presentation::MaterialDescription& material, const PlanetEffectDefaults& defaults) {
    const auto named = [](const std::string_view name) {
        return [name](const presentation::MaterialBinding& binding) { return core::iequals(binding.name, name); };
    };
    const AtmosphereBindPlan atmosphere = plan_atmosphere_bindings(
        std::any_of(material.bindings.begin(), material.bindings.end(), named("Atmosphere")),
        std::any_of(material.bindings.begin(), material.bindings.end(), named("AtmospherePower")), defaults);
    if (atmosphere.drop_model_atmosphere) std::erase_if(material.bindings, named("Atmosphere"));
    if (atmosphere.bind_default_atmosphere) material.bindings.push_back({"Atmosphere", *defaults.atmosphere});
    if (atmosphere.bind_default_power) material.bindings.push_back({"AtmospherePower", *defaults.atmosphere_power});
}

// The battle backdrop, populated and loading-screen planets: the rim inputs, the effect's cloud rate when the model sets
// none (GPR-05; no readable default means still clouds), and its city colour (GPR-03). The galaxy material draws no city
// lights, so it is not given the colour. A planet of an aliased Planet.fx (CEM-12) never comes here: it draws with the
// effect it really is.
inline void bind_battle_planet(presentation::MaterialDescription& material, const PlanetEffectDefaults& defaults) {
    bind_planet_atmosphere(material, defaults);
    const auto rate = [](const presentation::MaterialBinding& binding) { return core::iequals(binding.name, "CloudScrollRate"); };
    if (std::none_of(material.bindings.begin(), material.bindings.end(), rate) && defaults.cloud_scroll_rate)
        material.bindings.push_back({"CloudScrollRate", *defaults.cloud_scroll_rate});
    const auto city = [](const presentation::MaterialBinding& binding) { return core::iequals(binding.name, "CityColor"); };
    if (std::none_of(material.bindings.begin(), material.bindings.end(), city) && defaults.city_color)
        material.bindings.push_back({"CityColor", *defaults.city_color});
}

// GPR-04: the lit planet samples both normal maps, and the renderer takes no material with an unbound sampler. A map the
// model does not author reads as the original's unset sampler in that pass does: opaque black (legacy #9684). An authored one
// that does not load is the viewer's flat normal with no highlight. So a missing map never costs the planet.
[[nodiscard]] inline assets::Texture planet_normal_substitute(const bool authored) {
    assets::MipLevel mip;
    mip.width = 1;
    mip.height = 1;
    mip.row_pitch = 4;
    mip.bytes = authored ? std::vector<std::byte>{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{0}}
                         : std::vector<std::byte>{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255}};
    assets::Texture texture;
    texture.width = 1;
    texture.height = 1;
    texture.format = assets::PixelFormat::rgba8;
    texture.mips.push_back(std::move(mip));
    return texture;
}

// `load` uploads the named file for a binding and says whether it could; `add` uploads a substitute for one it did not.
template <typename Load, typename Add>
void bind_planet_normals(presentation::MaterialDescription& material,
                         const std::vector<std::pair<std::string, std::string>>& maps, Load&& load, Add&& add) {
    for (const std::string_view name : {std::string_view("NormalTexture"), std::string_view("CloudNormalTexture")}) {
        const std::string binding(name);
        const auto found = std::find_if(maps.begin(), maps.end(), [&](const auto& map) { return core::iequals(map.first, name); });
        const bool authored = found != maps.end();
        if (!authored || !load(binding, found->second)) add(binding, planet_normal_substitute(authored));
        material.bindings.push_back({binding, authored ? found->second : std::string("unset")});
    }
}

} // namespace eawr::viewer::galactic
