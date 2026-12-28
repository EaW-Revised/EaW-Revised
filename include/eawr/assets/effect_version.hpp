#pragma once

// The content fingerprint of a compiled effect file (docs/behaviour/checked-effects.md, CEV-01..03): the same for two files
// that draw the same, whatever compiler wrote them. tools/shaders/effect_version.py computes the same values.

#include "eawr/assets/effect.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eawr::assets {

struct EffectVersion final {
    std::uint64_t content{}; // everything the drawn technique does, but for the texture filter
    std::uint64_t filter{};  // the texture filters it asks for
    std::vector<std::string> anisotropic_textures{}; // texture parameters read with anisotropic minification (MT-10)
    friend bool operator==(const EffectVersion&, const EffectVersion&) = default;
};

// The largest effect file that is read for a version (our own limit; the largest known one has 60 KB).
inline constexpr std::uint64_t max_effect_file = 4U * 1024U * 1024U;

// Of the technique that is drawn at full detail: the first one that is not the editor's. None when the file holds something the
// fingerprint does not know how to describe, when it depends on the computer which technique is drawn, or when the file is too
// large: such a file is never taken for a checked one.
[[nodiscard]] std::optional<EffectVersion> effect_version(const EffectView& effect);
// The same for a file's bytes; also none when they are no compiled effect.
[[nodiscard]] std::optional<EffectVersion> effect_version(std::span<const std::byte> file);
// Of an effect that is mounted as source text only: its text without carriage returns. `filter` stays zero.
[[nodiscard]] std::optional<EffectVersion> effect_source_version(std::span<const std::byte> text);

// Whether the file says how the engine prepares a model's vertices for it (its _ALAMO_VERTEX_PROC parameter). The effects the
// engine uses for its own drawing, such as the terrain and the screen passes, have no such line.
[[nodiscard]] bool prepares_models(const EffectView& effect) noexcept;

// 16 lower-case hexadecimal digits, as the tool prints them.
[[nodiscard]] std::string to_hex(std::uint64_t fingerprint);

} // namespace eawr::assets
