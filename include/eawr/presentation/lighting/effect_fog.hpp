#pragma once

// R-FOG-07: the distance-fog curve an effect file's own vertex programs compute. The original runs whatever compiled effect
// the mounted chain supplies, so a mod that ships another fog arithmetic is drawn with it. The curve is read from the
// winning file once per load; nothing here knows a mod, and no fixed list of factors exists.

#include "eawr/assets/effect.hpp"
#include "eawr/presentation/lighting/distance_fog.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::lighting {

// Work limits. A file above the first is not opened: the mounted size is known before (the largest file of the original and of the
// mods looked at has 28 KB). A program above the second is not copied; it holds the longest program the shader format allows.
inline constexpr std::uint64_t effect_file_limit = 4U * 1024U * 1024U;
inline constexpr std::size_t fog_program_limit = 1024U * 1024U;

// The curve every vertex program of the effect that reads FOG_VALS computes, or nullopt when there is none, when two
// programs disagree or when the arithmetic is neither the straight line nor an exponential decay. The fog output is
// evaluated at sample distances; no instruction pattern is matched.
[[nodiscard]] std::optional<FogCurve> effect_fog_curve(const assets::EffectView& effect);

// Where the chain mounts the compiled file of a program: the shader folder first, then its terrain folder, which holds the
// ground's and the water's effects (the search order of ALDEFAULT-01). Empty when neither has it.
[[nodiscard]] std::string mounted_effect_path(const vfs::Vfs& filesystem, std::string_view program);

class EffectFogCurves final {
public:
    // Reads the compiled file of every fogged program (fogged_program_names) that the chain mounts. The effects of the ground and of
    // the water planes are read only when `ground` names them: a space map has none, and a land map only those it draws.
    [[nodiscard]] static EffectFogCurves read(const vfs::Vfs& filesystem, std::span<const std::string_view> ground = {});

    // The curve of a program (name with or without extension or folder, any case); the straight line when nothing is known.
    [[nodiscard]] FogCurve curve(std::string_view program) const;
    // Files whose curve was not recognised, or that are above the limit; they keep the straight line. For one log line per load.
    [[nodiscard]] const std::vector<std::string>& unrecognised() const noexcept { return unrecognised_; }
    // Programs with no compiled file in the chain; they keep the straight line too. Several exist only in mods.
    [[nodiscard]] const std::vector<std::string>& missing() const noexcept { return missing_; }
    // Programs that are not the straight line, by fog_program_key.
    [[nodiscard]] const std::map<std::string, FogCurve, std::less<>>& own() const noexcept { return curves_; }

private:
    std::map<std::string, FogCurve, std::less<>> curves_;
    std::vector<std::string> unrecognised_;
    std::vector<std::string> missing_;
};

} // namespace eawr::presentation::lighting
