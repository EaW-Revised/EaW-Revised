#pragma once

#include "distance_fog_source.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

// BP-75: gives one of our own Godot sources the depth band of MaterialDescription::depth_scale. The factor goes on the clip position,
// as in the translated programs (shader_material::depth_scale_uniform), and never on DEPTH in fragment(). The engine draws a solid
// surface twice: first its depth alone, then its colour where the depth fits. For the first draw it takes a plain material of its own
// unless the vertex stage writes the vertex or its position. A factor in fragment() alone is then missing from that depth, and the
// colour is thrown away: the planet was an empty disc.
namespace eawr::presentation::godot_backend::depth_band_source {

// Nothing for a source that places its vertices itself or can leave vertex() before its end.
[[nodiscard]] inline std::optional<std::string> banded(const std::string_view source, const float factor) {
    constexpr std::string_view signature = "void vertex()";
    if (!(factor > 0.0F && factor < 1.0F) || source.find("skip_vertex_transform") != std::string_view::npos) return std::nullopt;
    std::array<char, 64U> scale{};
    std::snprintf(scale.data(), scale.size(), "    POSITION.z *= %.1e;\n", static_cast<double>(factor));
    const std::string position = "    POSITION = PROJECTION_MATRIX * vec4((MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz, 1.0);\n"
        + std::string(scale.data());
    std::string result(source);
    if (source.find(signature) == std::string_view::npos) return result + "\nvoid vertex() {\n" + position + "}\n";
    const std::size_t open = distance_fog_source::detail::function_open_brace(source, signature);
    if (open == std::string_view::npos) return std::nullopt;
    const std::size_t close = distance_fog_source::detail::closing_brace(source, open);
    if (close == std::string_view::npos) return std::nullopt;
    const std::string_view body = source.substr(open, close - open);
    if (body.find("return") != std::string_view::npos || body.find("POSITION =") != std::string_view::npos) return std::nullopt;
    return result.insert(close, position);
}

} // namespace eawr::presentation::godot_backend::depth_band_source
