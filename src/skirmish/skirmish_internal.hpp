#pragma once

#include "eawr/skirmish/start.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::skirmish::detail {

[[nodiscard]] core::Diagnostic error(std::string_view code, std::string message);

[[nodiscard]] core::Result<void> validate_legacy_setup(std::span<const LobbySlot> slots,
    std::span<const std::string> factions, const std::string& path);

[[nodiscard]] std::string trim(std::string_view value);
[[nodiscard]] bool iequals(std::string_view left, std::string_view right) noexcept;
// Split on commas and whitespace, empties dropped.
[[nodiscard]] std::vector<std::string> tokens(std::string_view text);
// yes/true/1 and no/false/0 in any case; nullopt otherwise.
[[nodiscard]] std::optional<bool> boolean(std::string_view text);
// A boolean tag as retail reads it: true when the value is "1" or starts with Y or T in
// either case, false otherwise; an empty value or TBD leaves `fallback` (AU-80 to AU-82).
[[nodiscard]] bool retail_flag(std::string_view text, bool fallback);
// An authored decimal (Fixed::from_decimal after trimming); nullopt when empty or malformed.
[[nodiscard]] std::optional<Fixed> number(std::string_view text);
// Three or four integers in 0..255 separated by commas and/or whitespace.
[[nodiscard]] std::optional<std::array<std::uint8_t, 3>> colour(std::string_view text);

// A positive binary32 bit pattern as Q24 raw, exactly (bits below 2^-24 are dropped); nullopt for
// zero, a negative, a subnormal, an infinity, a NaN or a value past the Q24 range.
[[nodiscard]] std::optional<std::int64_t> q24_from_binary32_bits(std::uint32_t bits) noexcept;

// MV-51: the move bounds of a space map's bounds record: its camera box (GS-10a), the cube of +-5000 standing in for a
// missing map box. Nullopt when a corner is not representable in Q24.
[[nodiscard]] std::optional<sim::tactical::MoveBounds> move_bounds_of(const MapBoundsBits& bounds) noexcept;

// One mini of a chunk payload: its id byte, its size byte, then that many bytes. The first of an id
// wins (the same as the other chunk readers).
[[nodiscard]] std::optional<std::span<const std::byte>> mini_of(const std::vector<std::byte>& payload, std::uint8_t id);
// The binary32 bit pattern of the index-th value of a mini, little-endian; nullopt for a short
// mini, an infinity or a NaN.
[[nodiscard]] std::optional<std::uint32_t> binary32_bits(std::span<const std::byte> bytes, std::size_t index = 0);

// SK-20b: a team structure marker other than the team's Space_Station one: a placement whose object class is
// MultiplayerStructureMarker, named with the team prefix ("Team_NN_", any case) and carrying a
// Marker_For_Specific_Object_Type list, such as a mod's research or defence station position. Retail's skirmish
// ownership pass visits only the structure-marker class and requires the team prefix on the name (debug build, the
// class string sits beside the prefix string in the data), then reads the candidate list; a plain Marker-class object
// with a list is read elsewhere and is not replaced. Spawn and base-position markers carry no list and are never
// matched.
[[nodiscard]] inline bool is_other_station_marker(const MapPlacement& placement, const std::string_view team_prefix) {
    if (!placement.marker || placement.marker_for.empty() || placement.type.size() <= team_prefix.size()) return false;
    if (!iequals(placement.element, "MultiplayerStructureMarker")) return false;
    if (!iequals(std::string_view(placement.type).substr(0, team_prefix.size()), team_prefix)) return false;
    return !iequals(std::string_view(placement.type).substr(team_prefix.size()), "Space_Station");
}

// Content-wide setup validation, independent of any selected map. Placement
// errors sit between these two phases, matching read_start_inputs diagnostics.
struct SetupContentChecks final {
    std::optional<core::Diagnostic> before_placements, after_placements;
};
[[nodiscard]] SetupContentChecks inspect_setup_content(const vfs::Vfs& filesystem, const data::Catalog& catalog);
[[nodiscard]] core::Result<std::vector<MapPlacement>> inspect_setup_placements(const assets::Map& map,
    const std::string& path, const data::Catalog& catalog, const SetupContentChecks& checks);

// V-18: the fitted cell width and height of a space fog grid, from positive Q24 raw extents and cell size. Each axis
// takes ceil(extent / cell) cells, at most 512, and the spacing that fills the extent with them.
struct FogSpacing final {
    std::uint32_t cells_wide{};
    std::uint32_t cells_tall{};
    std::int64_t width{};
    std::int64_t height{};
};
[[nodiscard]] FogSpacing fitted_fog_spacing(std::int64_t extent_x, std::int64_t extent_y, std::int64_t cell) noexcept;

} // namespace eawr::skirmish::detail
