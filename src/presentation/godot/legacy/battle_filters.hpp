#pragma once

#include "eawr/assets/effect_name.hpp"
#include "eawr/presentation/godot/renderer.hpp"

#include <algorithm>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend::legacy {

// The adapter can have a second name or even draw two different files. Key the request by the
// authored surface, before the scene's single alias resolver chose that adapter.
inline std::string battle_filter_program(const std::string_view authored, const GodotRenderer::BattleFilters& filters) {
    for (const auto& [name, textures] : filters) {
        if (assets::same_effect(name, authored)) return name;
    }
    return {};
}

// MT-10. Change only mipmapped textures the adapter declares and the effect names. Leave addressing,
// screen, shadow and fog samplers alone. No text from the mounted file enters the program.
inline bool apply_battle_filters(std::string& source, const std::string_view program, const GodotRenderer::BattleFilters& filters) {
    const auto found = filters.find(program);
    if (found == filters.end()) return false;
    bool changed = false;
    constexpr std::string_view declaration = "uniform sampler2D ", separator = " : ";
    constexpr std::string_view linear = "filter_linear_mipmap,", nearest = "filter_nearest_mipmap,";
    std::size_t at = 0;
    while ((at = source.find(declaration, at)) != std::string::npos) {
        at += declaration.size();
        const auto end = source.find(' ', at);
        if (end == std::string::npos) break;
        const auto name = std::string_view(source).substr(at, end - at);
        if (source.compare(end, separator.size(), separator) != 0
            || std::find(found->second.begin(), found->second.end(), name) == found->second.end()) continue;
        at = end + separator.size();
        for (const auto hint : {linear, nearest}) {
            if (source.compare(at, hint.size(), hint) != 0) continue;
            source.replace(at, hint.size(), "filter_linear_mipmap_anisotropic,");
            changed = true;
            break;
        }
    }
    return changed;
}

} // namespace eawr::presentation::godot_backend::legacy
