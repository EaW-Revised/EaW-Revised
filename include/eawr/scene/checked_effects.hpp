#pragma once

// Which versions of an effect file the game's own shaders draw (docs/behaviour/checked-effects.md). A mod may change an effect
// in any update; our own shader stands for a file only when that very content was compared with it. Everything else is the
// native translation's to draw. The answer depends on the file's content alone, never on a mod's name or a file's date.

#include "eawr/assets/effect_version.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::scene {

// How a version was compared (CEV-05).
enum class CheckedAgainst : std::uint8_t {
    shader, // our shader's formula, on the same surfaces
    stock,  // the stock file, which our shader was written from
    origin, // it is the file our shader was written from
    unproven, // it differs, and which of the two is right is still open: ours keeps drawing it until that is known
    known_gap, // ours differs from the original, but the translator cannot draw the file: ours stays until it can
};

// How the file wants its first pass drawn (CEV-12). What the pass leaves open has the value of its phase.
enum class DrawPhase : std::uint8_t {
    terrain_mesh, // before the solid objects
    solid,        // with them, also for a missing or an unknown word (S-42)
    see_through,  // after the shadows of the units
    heat,         // last, bends the picture
};
enum class DrawBlend : std::uint8_t {
    none,
    with_strength, // only while the strength of the object is below one: solid otherwise
    mix,           // source alpha over the picture
    add,
};
enum class HiddenFaces : std::uint8_t { back, nothing };
struct DrawSettings final {
    DrawPhase phase{DrawPhase::solid};
    bool writes_depth{true};
    DrawBlend blend{};
    std::uint8_t alpha_limit{}; // a texel is drawn when its alpha is above this; zero: no test
    HiddenFaces hides{};
};

struct CheckedEffect final {
    std::string_view effect;     // the name without its extension, lower case
    std::uint64_t content{};     // assets::EffectVersion::content
    DrawSettings draws{};
    CheckedAgainst against{};
    float difference{};          // the largest one found, in steps of an 8-bit colour channel
    std::string_view known{};    // a difference that is accepted, in words; empty when there is none
    std::string_view drawn_as{}; // the selector of ours that was checked when it is not the effect's own (compiled_effect_alias)
};

// src/scene/checked_effects.inc, one line per version.
[[nodiscard]] std::span<const CheckedEffect> checked_effects() noexcept;
// `shader` in either spelling and any case; null when this content was not checked for this name.
[[nodiscard]] const CheckedEffect* find_checked_effect(std::string_view shader, std::uint64_t content) noexcept;

// Whether some checked version of this effect is drawn with another selector of ours than its own.
[[nodiscard]] bool has_checked_forms(std::string_view shader) noexcept;

// The effect file behind a shader name that one of our own shaders would draw.
struct MountedEffect final {
    std::string shader;                    // as a model names it
    std::optional<vfs::AssetRecord> file;  // the winning compiled file, or the source file when no compiled one is mounted
    std::optional<assets::EffectVersion> version; // none when the file cannot be read or described
    // What the translator is asked for: the file itself, with its folder, not the name.
    [[nodiscard]] std::string_view place() const noexcept { return file ? std::string_view(file->canonical_path) : std::string_view(shader); }
    [[nodiscard]] bool checked() const noexcept { return version && find_checked_effect(shader, version->content) != nullptr; }
};

// The names among `shaders` that a hand adapter, the planet or the environment route draws, each file once, in the order given.
// The versions are not read yet. A name with no effect file at all is left out: the built-in material draws it.
[[nodiscard]] std::vector<MountedEffect> own_shader_effects(const vfs::Vfs& filesystem, std::span<const std::string> shaders);
[[nodiscard]] std::optional<assets::EffectVersion> read_effect_version(const vfs::Vfs& filesystem, const vfs::AssetRecord& file);

// What the `gaps` policy gives to the translation in a mounted view, found from the effect files alone: no model is opened, so an
// effect may be in it that no model uses. Both lists are ordered by name.
struct EffectSurvey final {
    std::vector<std::string> gaps;        // files (paths) of effects a model can use and no other route draws or skips
    std::vector<MountedEffect> unchecked; // effects one of our own shaders draws, in a version that is not checked
    std::uint64_t files_read{};
    std::map<std::string, std::vector<std::string>, std::less<>> filters{}; // MT-10, keyed before any adapter alias
};
[[nodiscard]] EffectSurvey survey_effects(const vfs::Vfs& filesystem);

// One log line for an unchecked effect. `refusal` is the translator's reason, empty when it accepted the effect. It speaks of the
// scenes that ask the translation (a battle, a single model); the galaxy map and the loading screen always use our own shaders.
[[nodiscard]] std::string unchecked_effect_line(const MountedEffect& effect, std::string_view refusal);

} // namespace eawr::scene
