#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace eawr::presentation::particles {

struct EffectTags final {
    std::optional<std::uint32_t> alt;
    std::optional<std::uint32_t> lod;
    bool malformed{};
};

// Effect proxies use uppercase _ALT and _LOD followed by
// decimal digits. Reject malformed/duplicate selector text rather than using
// strtoul's permissive partial parse or inventing a selected variant.
[[nodiscard]] inline EffectTags parse_effect_tags(const std::string_view name) {
    EffectTags tags;
    const auto first_alt = name.find("_ALT");
    const auto first_lod = name.find("_LOD");
    std::size_t pos = std::min(first_alt, first_lod);
    if (pos == std::string_view::npos) return tags;
    while (pos < name.size()) {
        const bool alt = name.substr(pos).starts_with("_ALT");
        const bool lod = name.substr(pos).starts_with("_LOD");
        if (!alt && !lod) { tags.malformed = true; break; }
        pos += 4;
        if (pos == name.size() || !std::isdigit(static_cast<unsigned char>(name[pos]))) {
            tags.malformed = true; break;
        }
        std::uint32_t number = 0;
        while (pos < name.size() && std::isdigit(static_cast<unsigned char>(name[pos]))) {
            const auto digit = static_cast<std::uint32_t>(name[pos++] - '0');
            if (number > (std::numeric_limits<std::uint32_t>::max() - digit) / 10) {
                tags.malformed = true; return tags;
            }
            number = number * 10 + digit;
        }
        auto& target = alt ? tags.alt : tags.lod;
        if (target) { tags.malformed = true; break; }
        target = number;
        if (pos == name.size()) break;
        if (name[pos] != '_') { tags.malformed = true; break; }
    }
    return tags;
}

} // namespace eawr::presentation::particles
