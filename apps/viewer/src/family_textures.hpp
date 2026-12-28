#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/scene/scene.hpp"
#include "legacy/registry.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <type_traits>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The per-binding textures a legacy/ family samples besides BaseTexture (the
// bump colorize NormalTexture, #199), for every viewer upload site.
namespace eawr::presentation::godot_backend {

// The normal binding fallback: a flat
// tangent-space normal (128, 128, 255) with gloss alpha 0, so the sun lights
// the vertex normal and adds no highlight. A viewer policy, like the
// BaseTexture fallbacks (missing_texture.hpp); the scene records the texture_unresolved cause.
[[nodiscard]] inline assets::Texture family_placeholder_texture(const legacy::TexturePlaceholder placeholder) {
    assets::MipLevel mip;
    mip.width = 1;
    mip.height = 1;
    mip.row_pitch = 4;
    mip.bytes = placeholder == legacy::TexturePlaceholder::flat_normal
        ? std::vector<std::byte>{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{0}}
        : std::vector<std::byte>(4, std::byte{0});
    assets::Texture texture;
    texture.width = 1;
    texture.height = 1;
    texture.format = assets::PixelFormat::rgba8;
    texture.mips.push_back(std::move(mip));
    return texture;
}

// The names of the bindings, besides BaseTexture, that the effect's family samples as tangent-space normal maps: the ones
// that declare the flat-normal fallback. Read from the family table, so a new normal-mapped family needs no change here.
[[nodiscard]] inline std::vector<std::string_view> normal_binding_names(const scene::LegacySelector& selector) {
    std::vector<std::string_view> names;
    if (const legacy::Family* family = legacy::find_family(selector.program, selector.technique)) {
        for (const legacy::TextureBinding& binding : family->binding_textures)
            if (binding.placeholder == legacy::TexturePlaceholder::flat_normal) names.push_back(binding.name);
    }
    return names;
}

// Every binding, besides BaseTexture, that the effect's family samples as a texture, with whether it is a tangent-space
// normal map (the flat-normal fallback). The compose gives each its mip chain (#6725): the normal chain for the normal
// maps, the plain one for gloss, specular, wave, distortion and cloud textures.
struct SampledBinding final {
    std::string_view name;
    bool normal{};
};
[[nodiscard]] inline std::vector<SampledBinding> sampled_bindings(const scene::LegacySelector& selector) {
    std::vector<SampledBinding> bindings;
    if (const legacy::Family* family = legacy::find_family(selector.program, selector.technique)) {
        for (const legacy::TextureBinding& binding : family->binding_textures)
            bindings.push_back({binding.name, binding.placeholder == legacy::TexturePlaceholder::flat_normal});
    }
    return bindings;
}

// One entry per texture the material's family samples besides BaseTexture,
// loaded by declared name as an optional value or a shared immutable texture. A binding
// that is missing or not a texture gets no entry: the renderer then refuses
// the material with its own diagnostic.
template <typename Load>
[[nodiscard]] std::vector<GodotRenderer::BindingTexture> family_binding_textures(
    const MaterialDescription& material, const std::span<const legacy::TextureBinding> sampled, Load&& load) {
    std::vector<GodotRenderer::BindingTexture> result;
    for (const legacy::TextureBinding& texture : sampled) {
        const std::string_view name = texture.name;
        const MaterialBinding* binding = legacy::bindings::find(material, name);
        const auto* declared = binding == nullptr ? nullptr : std::get_if<std::string>(&binding->value);
        if (declared == nullptr) continue;
        auto loaded = load(*declared);
        if (!loaded) {
            result.push_back({std::string(name), family_placeholder_texture(texture.placeholder)});
        } else if constexpr (std::is_same_v<decltype(loaded), std::shared_ptr<const assets::Texture>>) {
            result.push_back({std::string(name), {}, std::move(loaded)});
        } else {
            result.push_back({std::string(name), std::move(*loaded)});
        }
    }
    return result;
}

template <typename Load>
[[nodiscard]] std::vector<GodotRenderer::BindingTexture> family_binding_textures(
    const MaterialDescription& material, Load&& load) {
    return family_binding_textures(material, legacy::binding_textures(material), std::forward<Load>(load));
}

} // namespace eawr::presentation::godot_backend
