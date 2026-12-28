#pragma once

#include "eawr/assets/effect.hpp"

#include <span>
#include <string_view>

namespace eawr::presentation::lighting {

// Whether any program of the effect, or the calculation before it, takes a scene input with one of these semantics. Every
// effect file declares the shared inputs, so the parameter list alone says nothing.
[[nodiscard]] bool effect_takes_input(const assets::EffectView& effect, std::span<const std::string_view> semantics);

} // namespace eawr::presentation::lighting
