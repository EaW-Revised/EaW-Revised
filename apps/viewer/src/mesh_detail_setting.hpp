#pragma once

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace eawr::viewer {

// One value of the mounted GraphicDetails.xml's Default_<level> preset, following Based_On; nullopt when the file, the
// preset or the value is missing. Project fallback until hardware matching exists: use the mounted Default_N family.
[[nodiscard]] inline std::optional<std::string> graphic_detail_text(const vfs::Vfs& filesystem, const int level,
                                                                    const std::string_view tag) {
    auto document = data::load_document(filesystem, "data/xml/graphicdetails.xml");
    if (!document) return std::nullopt;
    const data::XmlNode* enumeration = nullptr;
    for (const auto& child : document.value().root.children)
        if (core::iequals(child.name, "GraphicDetailLevelEnumeration")) enumeration = &child;
    if (!enumeration) return std::nullopt;
    std::string name = "Default_" + std::to_string(std::clamp(level, 0, 3));
    std::unordered_set<std::string> seen;
    while (seen.insert(name).second) {
        const data::XmlNode* preset = nullptr;
        for (const auto& node : enumeration->children) {
            if (!core::iequals(node.name, "GraphicDetailLevel")) continue;
            for (const auto& attribute : node.attributes)
                if (core::iequals(attribute.name, "name") && core::iequals(attribute.value, name)) preset = &node;
        }
        if (!preset) return std::nullopt;
        const data::XmlNode* parent = nullptr;
        for (const auto& child : preset->children) {
            if (core::iequals(child.name, tag)) return std::string(core::trim_view(child.raw_text, core::xml_whitespace));
            if (core::iequals(child.name, "Based_On")) parent = &child;
        }
        if (!parent) return std::nullopt;
        name = std::string(core::trim_view(parent->raw_text, core::xml_whitespace));
        if (name.empty()) return std::nullopt;
    }
    return std::nullopt;
}

// A null result means the caller must use the documented most-detailed fallback.
[[nodiscard]] inline std::optional<float> mesh_detail_setting(const vfs::Vfs& filesystem, const int level) {
    const auto text = graphic_detail_text(filesystem, level, "MeshDetail");
    if (!text) return std::nullopt;
    float value{};
    const auto parsed = core::from_chars(text->data(), text->data() + text->size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text->data() + text->size() || !std::isfinite(value)
        || value < 0.0F || value > 1.0F) return std::nullopt;
    return value;
}

// TextureMipLevel of each basic detail level 0..3: the top mip levels left out of every texture (#3045). A missing or
// unusable value leaves none out.
[[nodiscard]] inline std::array<int, 4> texture_mip_levels(const vfs::Vfs& filesystem) {
    std::array<int, 4> levels{};
    for (int level = 0; level < 4; ++level) {
        const auto text = graphic_detail_text(filesystem, level, "TextureMipLevel");
        int value{};
        if (!text) continue;
        const auto parsed = std::from_chars(text->data(), text->data() + text->size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == text->data() + text->size())
            levels[static_cast<std::size_t>(level)] = std::max(value, 0);
    }
    return levels;
}

} // namespace eawr::viewer
