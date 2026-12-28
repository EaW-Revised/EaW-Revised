#pragma once

#include "eawr/data/xml.hpp"
#include "eawr/presentation/particles/particles.hpp"
#include "eawr/presentation/space/shield_hits.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend::battle_effects_detail {

[[nodiscard]] inline std::vector<float> numbers(std::string_view text) {
    std::vector<float> result;
    std::string token;
    const auto flush = [&] {
        if (token.empty()) return;
        char* end = nullptr;
        const float value = std::strtof(token.c_str(), &end);
        if (end == token.c_str() + token.size() && std::isfinite(value)) result.push_back(value);
        token.clear();
    };
    for (const char character : text) {
        if (character == ',' || std::isspace(static_cast<unsigned char>(character))) flush();
        else token.push_back(character);
    }
    flush();
    return result;
}

[[nodiscard]] inline std::uint32_t particle_lifetime_frames(const data::EffectiveObject& object) {
    const auto* field = object.value("Particle_Lifetime_Frames");
    if (!field) return 0;
    const auto lifetime = numbers(field->value.raw_text);
    return lifetime.empty() ? 0U : static_cast<std::uint32_t>(std::max(0.0F, lifetime.front()));
}

[[nodiscard]] constexpr bool should_detach(std::uint32_t age, std::uint32_t lifetime, bool detached) {
    return !detached && age >= lifetime;
}

[[nodiscard]] constexpr bool use_reduced_impact(std::uint32_t outcome, std::string_view reduced) {
    return (outcome & sim::tactical::hit_outcome_armor_reduced) != 0U && !reduced.empty();
}

[[nodiscard]] inline particles::Vec3 vec(const space::Vec3d& value) {
    return {static_cast<float>(value[0]), static_cast<float>(value[1]), static_cast<float>(value[2])};
}

[[nodiscard]] inline particles::Vec3 add(const particles::Vec3 a, const particles::Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
[[nodiscard]] inline particles::Vec3 scale(const particles::Vec3 a, const float s) { return {a.x * s, a.y * s, a.z * s}; }

struct DeathFrame final {
    space::Vec3d position;
    particles::Basis3 basis;

    // Keep the particle basis and offset in float until the final world translation.
    [[nodiscard]] space::Vec3d hardpoint(particles::Vec3 local) const {
        const auto world = add(add(scale(basis.x, local.x), scale(basis.y, local.y)), scale(basis.z, local.z));
        return {position[0] + world.x, position[1] + world.y, position[2] + world.z};
    }
};

[[nodiscard]] inline DeathFrame death_frame(space::Vec3d position, double yaw, double roll, double pitch) {
    const auto axes = space::live_unit_axes(yaw, roll, pitch);
    return {position, {vec(axes.x), vec(axes.y), vec(axes.z)}};
}

} // namespace eawr::presentation::godot_backend::battle_effects_detail
