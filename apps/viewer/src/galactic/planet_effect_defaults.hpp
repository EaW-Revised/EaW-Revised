#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/vfs/vfs.hpp"

#include <optional>

namespace eawr::viewer::galactic {

// The mounted planet effect's declared defaults for the material fields a model may omit (what the effect itself uses when
// the model does not set the field). Absent = the effect declares no readable default.
struct PlanetEffectDefaults final {
    std::optional<float> cloud_scroll_rate;
    std::optional<float> atmosphere_power;
    std::optional<assets::Vec4f> atmosphere;
};

// Reads data/art/shaders/planet.fxo. An unreadable effect gives no defaults at all.
[[nodiscard]] PlanetEffectDefaults mounted_planet_defaults(const vfs::Vfs& filesystem);

// GPR-01 (legacy #9964): which atmosphere inputs the galaxy planet material binds. The rim factor is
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

} // namespace eawr::viewer::galactic
