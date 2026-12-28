#pragma once

// The shader program names the space environment draws itself, and which environment route each one takes. One table:
// the environment scene's route selection and the load check's shader audit both read it, so they cannot drift apart.

#include "eawr/assets/effect_name.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace eawr::assets {

enum class EnvironmentShaderKind : std::uint8_t {
    none,
    meshgloss,
    meshadditive,
    meshadditive2x,
    meshadditive_vcolor,
    skydome,
    planet,
    nebula,
    legacy_mesh,
};

// `name` is one spelling of the effect; the lookups accept its .fx and .fxo spellings alike (effect_name.hpp).
struct EnvironmentShaderName final {
    std::string_view name;
    EnvironmentShaderKind kind;
    // True when only the environment draws this program: a surface placed on a unit or prop is not drawn, and the model
    // is normally the map's own sky. The load check names the ones an object other than a sky uses (sky_effect_notes).
    bool environment_only;
};

inline constexpr std::array<EnvironmentShaderName, 11> environment_shader_names{{
    {"MeshGloss.fx", EnvironmentShaderKind::meshgloss, false},
    {"MeshGlossForStarfields.fxo", EnvironmentShaderKind::meshgloss, true},
    {"MeshAdditive.fx", EnvironmentShaderKind::meshadditive, false},
    {"MeshAdditive2x.fxo", EnvironmentShaderKind::meshadditive2x, false},
    {"MeshAdditiveVColor.fx", EnvironmentShaderKind::meshadditive_vcolor, false},
    {"Skydome.fx", EnvironmentShaderKind::skydome, true},
    {"Planet.fx", EnvironmentShaderKind::planet, false},
    {"Nebula.fx", EnvironmentShaderKind::nebula, false},
    // The alpha companion of the planet model stays with that model's owner.
    {"MeshAlpha.fx", EnvironmentShaderKind::legacy_mesh, false},
    {"Planet_Deathstar.fx", EnvironmentShaderKind::legacy_mesh, false},
    // CEM-31: background planets, suns and water sheets of a mod.
    {"stargate3.fx", EnvironmentShaderKind::legacy_mesh, false},
}};

[[nodiscard]] constexpr EnvironmentShaderKind environment_shader_kind(const std::string_view shader) noexcept {
    for (const EnvironmentShaderName& entry : environment_shader_names) {
        if (same_effect(shader, entry.name)) return entry.kind;
    }
    return EnvironmentShaderKind::none;
}

[[nodiscard]] constexpr bool is_environment_only_shader(const std::string_view shader) noexcept {
    for (const EnvironmentShaderName& entry : environment_shader_names) {
        if (entry.environment_only && same_effect(shader, entry.name)) return true;
    }
    return false;
}

} // namespace eawr::assets
