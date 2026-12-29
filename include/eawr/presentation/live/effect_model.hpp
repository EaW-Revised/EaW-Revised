#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/particles/contact_frame.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/particles/proxy_binding.hpp"
#include "eawr/presentation/particles/render.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// Effect objects whose model is a mesh model with particle children instead of one particle system
// (docs/behaviour/walks/land-abilities.md WLAB-86). Presentation only.
namespace eawr::presentation::live {

// The DYNAMIC_TRANSFORM behaviour of an effect object, as authored.
struct DynamicTransform final {
    std::uint32_t delay_frames{};
    float start_scale{1.0F}, end_scale{1.0F};
    float seconds{1.0F}; // the colour's smooth time; the scale always takes one second
    std::array<float, 4> start_colour{1.0F, 1.0F, 1.0F, 1.0F}, end_colour{1.0F, 1.0F, 1.0F, 1.0F};
};

// What the effect shows `age` services after it was made.
struct EffectStep final {
    float scale{1.0F};
    std::array<float, 3> light{1.0F, 1.0F, 1.0F}; // the object light scale, its alpha multiplied in
};

namespace effect_model_detail {
// A critically damped approach to `target`, one logical frame at a time.
struct Smoothed final {
    float value{}, target{}, velocity{};
    void advance(const float smooth_seconds) noexcept {
        if (!(smooth_seconds > 0.0F)) { value = target; return; }
        constexpr float frame = 1.0F / static_cast<float>(sim::tactical::logical_frames_per_second);
        const float omega = 2.0F / smooth_seconds;
        const float x = omega * frame;
        const float decay = 1.0F / (1.0F + x + 0.48F * x * x + 0.235F * x * x * x);
        const float away = value - target;
        const float change = (velocity + omega * away) * frame;
        velocity = (velocity - omega * change) * decay;
        value = target + (away + change) * decay;
    }
};
} // namespace effect_model_detail

// The steps for the ages 0 to `lifetime`. `own_scale` is the Scale_Factor of an object without a transform. The effect hangs on
// a unit: there each service multiplies the smoothed scale into the scale the object already has, so it grows far past End_Scale.
[[nodiscard]] inline std::vector<EffectStep> effect_steps(const std::optional<DynamicTransform>& transform, const float own_scale,
    const std::uint32_t lifetime) {
    constexpr std::uint32_t longest = 3600; // two minutes; the last step stands for every later one
    constexpr float largest = 1.0e4F;
    std::vector<EffectStep> steps;
    if (!transform) { steps.push_back({own_scale, {1.0F, 1.0F, 1.0F}}); return steps; }
    const auto count = std::min(lifetime, longest);
    steps.reserve(std::size_t{count} + 1U);
    using effect_model_detail::Smoothed;
    Smoothed size{transform->start_scale, transform->end_scale};
    std::array<Smoothed, 4> colour{};
    for (std::size_t i = 0; i < colour.size(); ++i) colour[i] = {transform->start_colour[i], transform->end_colour[i]};
    float scale = transform->start_scale;
    for (std::uint32_t age = 0; age <= count; ++age) {
        if (age > transform->delay_frames) {
            size.advance(1.0F);
            for (auto& channel : colour) channel.advance(transform->seconds);
            scale = std::clamp(scale * size.value, -largest, largest);
        }
        steps.push_back({scale, {colour[0].value * colour[3].value, colour[1].value * colour[3].value,
            colour[2].value * colour[3].value}});
    }
    return steps;
}

[[nodiscard]] inline EffectStep effect_step(const std::vector<EffectStep>& steps, const std::uint64_t age) {
    return steps.empty() ? EffectStep{} : steps[static_cast<std::size_t>(std::min<std::uint64_t>(age, steps.size() - 1U))];
}

// An attached model is drawn under its carrier's light scale: the two multiply, before a vertex colour saturates.
[[nodiscard]] constexpr std::array<float, 3> carried_light(const std::array<float, 3>& own, const std::array<float, 3>& carrier) noexcept {
    return {own[0] * carrier[0], own[1] * carrier[1], own[2] * carrier[2]};
}

// One additive surface in the model's own space, bones applied (A-01 to A-10 of meshadditive-sun-billboard.md).
struct EffectMesh final {
    struct Corner final { particles::Vec3 position{}; float u{}, v{}; };
    std::string texture;
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F};
    std::array<float, 2> scroll{}; // per second
    std::vector<Corner> corners;
    std::vector<std::uint32_t> indices;
};
struct EffectChild final {
    std::string name; // the particle system's file, as the model names it
    particles::EmitterFrame frame;
    // The first mesh on the parent of the child's bone, for a system whose particles are born on a mesh; its bone's frame as
    // seen from the child. Null when there is none.
    std::shared_ptr<const particles::MeshBinding> surface;
    particles::EmitterFrame surface_offset{};
};
struct EffectModel final {
    std::vector<EffectMesh> meshes;
    std::vector<EffectChild> children;
    std::vector<std::string> undrawn; // effects of visible surfaces this path does not draw
};

[[nodiscard]] inline std::optional<EffectModel> effect_model(const assets::Model& model) {
    const auto frames = units::bind_frames(model);
    if (!frames) return std::nullopt;
    const auto frame_of = [&](const std::int64_t bone) {
        return bone >= 0 && static_cast<std::size_t>(bone) < frames.value().size()
            ? particles::source_emitter_frame(frames.value()[static_cast<std::size_t>(bone)]) : particles::EmitterFrame{};
    };
    EffectModel result;
    for (const auto& mesh : model.meshes) {
        if (!mesh.visible || mesh.collidable) continue;
        const auto frame = frame_of(mesh.bone);
        for (const auto& surface : mesh.submeshes) {
            if (!assets::same_effect(surface.shader, "MeshAdditive.fx")) { result.undrawn.push_back(surface.shader); continue; }
            EffectMesh drawn;
            for (const auto& parameter : surface.parameters) {
                if (core::iequals(parameter.name, "BaseTexture")) {
                    if (const auto* name = std::get_if<std::string>(&parameter.value)) drawn.texture = *name;
                } else if (core::iequals(parameter.name, "Color")) {
                    if (const auto* four = std::get_if<assets::Vec4f>(&parameter.value)) drawn.colour = {four->x, four->y, four->z};
                    else if (const auto* three = std::get_if<assets::Vec3f>(&parameter.value))
                        drawn.colour = {three->x, three->y, three->z};
                } else if (core::iequals(parameter.name, "UVScrollRate")) {
                    if (const auto* rate = std::get_if<assets::Vec4f>(&parameter.value)) drawn.scroll = {rate->x, rate->y};
                }
            }
            if (drawn.texture.empty() || surface.indices.size() < 3U) continue;
            drawn.corners.reserve(surface.vertices.size());
            for (const auto& vertex : surface.vertices) {
                const auto turned = particles::contact_vector(frame.basis, {vertex.position.x, vertex.position.y, vertex.position.z});
                drawn.corners.push_back({{frame.origin.x + turned.x, frame.origin.y + turned.y, frame.origin.z + turned.z},
                    vertex.texcoord[0].x, vertex.texcoord[0].y});
            }
            for (const auto index : surface.indices) {
                if (index >= drawn.corners.size()) return std::nullopt;
                drawn.indices.push_back(index);
            }
            drawn.indices.resize(drawn.indices.size() / 3U * 3U);
            result.meshes.push_back(std::move(drawn));
        }
    }
    for (std::size_t index = 0; index < model.proxies.size(); ++index) {
        const auto& proxy = model.proxies[index];
        if (!proxy.visible) continue;
        EffectChild child{proxy.name, frame_of(static_cast<std::int64_t>(proxy.bone)), {}, {}};
        if (auto bound = particles::bind_proxy_mesh(model, index))
            if (const auto offset = particles::contact_local_frame(child.frame,
                    frame_of(static_cast<std::int64_t>(bound.value().owner_bone)))) {
                child.surface = std::make_shared<const particles::MeshBinding>(std::move(bound.value().binding));
                child.surface_offset = *offset;
            }
        result.children.push_back(std::move(child));
    }
    return result;
}

// The surface to spawn and move a child's system with. Only a system with a mesh emitter keeps a binding (EffectRegistry's own
// test), so any other child has none, whatever its bone's parent carries: placing a mesh it does not hold is an error.
[[nodiscard]] inline std::shared_ptr<const particles::MeshBinding> child_surface(const EffectChild& child,
    const particles::SystemDefinition* const system) {
    const bool on_mesh = system != nullptr && std::any_of(system->emitters.begin(), system->emitters.end(),
        [](const auto& emitter) { return emitter.creator_id == 35; }); // 35: emits from a mesh
    return on_mesh ? child.surface : nullptr;
}

// The effect object on a bone: it follows the bone's place and turn. The original divides by the carrier's scale, so the
// carrier's size does not change the effect.
[[nodiscard]] inline particles::EmitterFrame effect_frame(const particles::EmitterFrame& bone, const float scale) noexcept {
    const auto sized = [scale](const particles::Vec3 axis) {
        const float length = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        const float by = length > 0.0F ? scale / length : 0.0F;
        return particles::Vec3{axis.x * by, axis.y * by, axis.z * by};
    };
    return {bone.origin, {sized(bone.basis.x), sized(bone.basis.y), sized(bone.basis.z)}};
}

// Appends the surface's triangles that face `eye`: a shell shows its near wall only, and nothing once it has passed the camera.
// The texture scrolls by the scene time, and each colour channel saturates at the vertex.
inline void append_effect_mesh(particles::VertexStream& stream, const EffectMesh& mesh, const particles::EmitterFrame& frame,
    const std::array<float, 3>& light, const double seconds, const particles::Vec3 eye) {
    const auto first = static_cast<std::uint32_t>(stream.vertices.size());
    const auto channel = [&](const std::size_t i) { return std::clamp(mesh.colour[i] * light[i], 0.0F, 1.0F); };
    const particles::Color colour{channel(0), channel(1), channel(2), 1.0F};
    const auto offset = [seconds](const float rate) { return static_cast<float>(std::fmod(seconds * static_cast<double>(rate), 1.0)); };
    const float u = offset(mesh.scroll[0]), v = offset(mesh.scroll[1]);
    for (const auto& corner : mesh.corners) {
        const auto turned = particles::contact_vector(frame.basis, corner.position);
        stream.vertices.push_back({{frame.origin.x + turned.x, frame.origin.y + turned.y, frame.origin.z + turned.z}, colour,
            corner.u + u, corner.v + v});
    }
    const auto from = [](const particles::Vec3 a, const particles::Vec3 b) { return particles::Vec3{b.x - a.x, b.y - a.y, b.z - a.z}; };
    const auto held = stream.indices.size();
    for (std::size_t i = 0; i + 2U < mesh.indices.size(); i += 3U) {
        const auto& a = stream.vertices[first + mesh.indices[i]].position;
        const auto ab = from(a, stream.vertices[first + mesh.indices[i + 1U]].position);
        const auto ac = from(a, stream.vertices[first + mesh.indices[i + 2U]].position);
        const auto view = from(a, eye);
        // The corners run counter-clockwise around the outward normal.
        if (!((ab.y * ac.z - ab.z * ac.y) * view.x + (ab.z * ac.x - ab.x * ac.z) * view.y + (ab.x * ac.y - ab.y * ac.x) * view.z > 0.0F))
            continue;
        for (std::size_t corner = 0; corner < 3U; ++corner) stream.indices.push_back(first + mesh.indices[i + corner]);
        ++stream.triangles;
    }
    if (stream.indices.size() == held) stream.vertices.resize(first); // nothing to draw: leave no corners without triangles
}

} // namespace eawr::presentation::live
