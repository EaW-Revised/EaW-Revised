#pragma once

#include "eawr/data/xml.hpp"
#include "eawr/presentation/live/effect_model.hpp"
#include "eawr/presentation/particles/particles.hpp"
#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/space/shield_hits.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <optional>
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

[[nodiscard]] inline float scale_factor(const data::EffectiveObject& object) {
    const auto* field = object.value("Scale_Factor");
    const auto scale = field ? numbers(field->value.raw_text) : std::vector<float>{};
    return scale.empty() ? 1.0F : scale.front();
}

// WLAB-86: the DYNAMIC_TRANSFORM behaviour of an effect object. The defaults of absent tags are this project's (unverified).
[[nodiscard]] inline std::optional<live::DynamicTransform> dynamic_transform(const data::EffectiveObject& object, const bool land) {
    const auto has = [&](const std::string_view list) {
        const auto* field = object.value(list);
        if (!field) return false;
        std::string text = field->value.raw_text;
        for (auto& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return text.find("DYNAMIC_TRANSFORM") != std::string::npos;
    };
    if (!has("Behavior") && !has(land ? "LandBehavior" : "SpaceBehavior")) return std::nullopt;
    const auto read = [&](const std::string_view tag) {
        const auto* field = object.value(tag);
        return field ? numbers(field->value.raw_text) : std::vector<float>{};
    };
    const auto one = [&](const std::string_view tag, const float absent) {
        const auto values = read(tag);
        return values.empty() ? absent : values.front();
    };
    const auto colour = [&](const std::string_view tag) {
        std::array<float, 4> result{1.0F, 1.0F, 1.0F, 1.0F};
        const auto values = read(tag);
        std::copy_n(values.begin(), std::min(values.size(), result.size()), result.begin());
        return result;
    };
    live::DynamicTransform result;
    constexpr float longest_delay = 3600.0F; // seconds; keeps a broken mod value inside the frame counter
    result.delay_frames = static_cast<std::uint32_t>(std::clamp(one("Dynamic_Transform_Delay_Seconds", 0.0F), 0.0F, longest_delay)
        * static_cast<float>(sim::tactical::logical_frames_per_second));
    result.start_scale = one("Dynamic_Transform_Start_Scale", 1.0F);
    result.end_scale = one("Dynamic_Transform_End_Scale", 1.0F);
    result.seconds = one("Dynamic_Transform_Seconds", 1.0F);
    result.start_colour = colour("Dynamic_Transform_Start_Color");
    result.end_colour = colour("Dynamic_Transform_End_Color");
    return result;
}

// WLAB-86: a mesh surface of an effect: ONE/ONE, depth tested, no depth write, a texture that wraps. The stream holds front faces only.
[[nodiscard]] inline particles::EmitterRenderPlan effect_mesh_plan(const std::string& texture) {
    particles::EmitterRenderPlan plan;
    plan.family = particles::RenderFamily::billboard;
    plan.blend_selector = 1; plan.program = "Engine/PrimAdditive.fx"; plan.technique = "t1";
    plan.blend = particles::Blend::additive; plan.phase = particles::DrawPhase::transparent;
    plan.depth_test = true; plan.depth_write = false; plan.drawable = true; plan.repeat_sampling = true;
    plan.texture = texture;
    return plan;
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
