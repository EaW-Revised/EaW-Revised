#pragma once

#include "eawr/data/xml_fwd.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The lens flare of the sun (docs/behaviour/sun-lens-flare.md, LFL-01..LFL-09): the flare list of the mounted game and how strong
// it is in a view. Pure CPU; the viewer draws it (apps/viewer/src/lens_flare_view.hpp).
namespace eawr::vfs { class Vfs; }

namespace eawr::presentation::space {

// One part: a square cell of the flare texture on the line from the sun through the middle of the picture.
struct LensFlarePart final {
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F};
    float radius{};
    float fraction{}; // 0 at the sun, 1 in the middle of the picture, 2 as far beyond it
    std::int32_t slot_x{}, slot_y{}, slots{1}; // the texture holds slots x slots cells
};
struct LensFlare final {
    std::string name;
    std::vector<LensFlarePart> parts;
};
struct LensFlares final {
    std::vector<LensFlare> flares;
    std::vector<std::string> notes; // what could not be read
    [[nodiscard]] const LensFlare* find(std::string_view name) const noexcept; // letter case does not count
};
inline constexpr std::string_view lens_flare_list = "data/xml/lensflares.xml";
inline constexpr std::string_view lens_flare_texture = "lensflare.tga"; // LFL-02: the same for every flare

[[nodiscard]] LensFlares read_lens_flares(const data::XmlNode& root);
[[nodiscard]] LensFlares load_lens_flares(const vfs::Vfs& filesystem);

// LFL-03, LFL-04: seen from the eye, a part of radius 1 is one unit wide to each side at eleven units of depth, and the first
// part's middle stands at ten elevenths of the sun's own offset from the middle of the picture.
inline constexpr float lens_flare_unit = 1.0F / 11.0F;
inline constexpr float lens_flare_sun_offset = 10.0F / 11.0F;

// LFL-05: 1 with the sun in the middle of the view, 0 from 60 degrees beside it on. `cosine` is that of the angle between the
// view axis and the direction to the sun.
[[nodiscard]] float lens_flare_strength(double cosine) noexcept;
// LFL-06: up at once, down by 2 a second; with the target 0 it goes out at once.
[[nodiscard]] float lens_flare_follow(float shown, float target, double seconds) noexcept;

} // namespace eawr::presentation::space
