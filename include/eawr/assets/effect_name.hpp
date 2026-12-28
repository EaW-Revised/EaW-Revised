#pragma once

// The one rule for comparing the effect names materials author (CEM-05): a name's source spelling (.fx) and compiled
// spelling (.fxo) are the same effect, ASCII case-insensitively. Any other suffix, or none, is a different name.

#include "eawr/core/text.hpp"

#include <string_view>

namespace eawr::assets {

// The name without its .fx or .fxo suffix; empty when it carries neither.
[[nodiscard]] constexpr std::string_view effect_stem(const std::string_view name) noexcept {
    for (const std::string_view suffix : {std::string_view(".fx"), std::string_view(".fxo")}) {
        if (name.size() > suffix.size() && core::iequals(name.substr(name.size() - suffix.size()), suffix)) {
            return name.substr(0, name.size() - suffix.size());
        }
    }
    return {};
}

[[nodiscard]] constexpr bool same_effect(const std::string_view left, const std::string_view right) noexcept {
    const std::string_view stem = effect_stem(left);
    return !stem.empty() && core::iequals(stem, effect_stem(right));
}

} // namespace eawr::assets
