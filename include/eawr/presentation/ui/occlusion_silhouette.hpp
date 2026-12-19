#pragma once

#include "eawr/data/xml_fwd.hpp"

#include <array>
#include <cstdint>
#include <optional>

// Occlusion silhouettes (docs/behaviour/occlusion-silhouettes.md, OS-01 to OS-07): a unit hidden behind other
// geometry is drawn as a flat silhouette. This header holds the engine-free rule: whether a unit shows one and which
// colour it takes. The renderer (GodotRenderer::set_occlusion_silhouette) draws it.
namespace eawr::presentation::ui {

// OS-04: the silhouette's alpha byte (0x80), for every owner and mode.
inline constexpr std::uint8_t occlusion_silhouette_alpha = 0x80;

// OS-01: the per-type tag Occlusion_Silhouette_Enabled. A type without the tag does not show one; an unparsable or
// empty value reads like the other object-type booleans (AU-82).
[[nodiscard]] bool occlusion_silhouette_type_enabled(const data::EffectiveObject& object);

// What one unit needs to decide. `type_enabled` is OS-01, `constant_enabled` the game constant (OS-02).
struct OcclusionSilhouetteInput {
    bool type_enabled{};
    bool constant_enabled{true};
    bool death_clone{};   // OS-03: a death-sequence clone never shows one
    bool dead{};          // OS-03
    bool multiplayer_mode{}; // OS-05: LAN or online match; a solo game and a skirmish are not
    std::optional<std::array<std::uint8_t, 3>> lobby_colour; // the owner's lobby player colour
    std::optional<std::array<std::uint8_t, 3>> faction_colour; // the owner faction's resolver colour (WGUI-187)
    bool land_player_view{}; // OS-R3: a player in a standalone land skirmish
};

struct OcclusionSilhouetteStyle {
    std::array<std::uint8_t, 3> rgb{};
    std::uint8_t alpha{occlusion_silhouette_alpha};
    friend bool operator==(const OcclusionSilhouetteStyle&, const OcclusionSilhouetteStyle&) = default;
};

// OS-03 to OS-05: nothing when the unit shows no silhouette (the pass is removed); otherwise its colour. An owner
// without the colour the mode needs shows none rather than an invented one.
[[nodiscard]] std::optional<OcclusionSilhouetteStyle> occlusion_silhouette_style(const OcclusionSilhouetteInput& input);

} // namespace eawr::presentation::ui
