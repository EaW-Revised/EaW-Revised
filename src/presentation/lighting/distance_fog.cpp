#include "eawr/presentation/lighting/distance_fog.hpp"

#include "eawr/core/text.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string>

namespace eawr::presentation::lighting {
namespace {

constexpr float start_cap = 10000.0F;
constexpr float unset_start = 10000.0F, unset_end = 15000.0F; // the original's range before any environment is applied

// Nothing for a range whose slope is not a finite number below zero.
[[nodiscard]] std::optional<FogVals> range_vals(const float start, const float end) noexcept {
    if (!(start < end)) return std::nullopt;
    const float slope = 1.0F / (start - end);
    const FogVals vals{slope, -(end * slope)};
    if (!(vals.x < 0.0F) || !std::isfinite(vals.x) || !std::isfinite(vals.y)) return std::nullopt;
    return vals;
}

[[nodiscard]] bool read_float(const std::span<const std::byte> bytes, const std::size_t offset, float& out) noexcept {
    if (bytes.size() < offset + 4U) return false; // a longer mini is read as its prefix (R-DEC-03)
    std::uint32_t raw{};
    std::memcpy(&raw, bytes.data() + offset, 4U);
    out = std::bit_cast<float>(raw);
    return std::isfinite(out);
}

// Effects whose vertex stage writes the fog factor from FOG_VALS (measured on the installed effect files' vertex stages;
// the other effects write a constant fog output).
constexpr std::array<std::string_view, 38> fogged_programs{
    "batchmeshalpha", "batchmeshgloss", "fsameshglow", "meshadditivereflection", "meshalpha", "meshalphagloss", "meshalphascroll", "meshbumpalphacolorize", "meshbumpcolorize",
    "meshbumplight", "meshbumpreflectcolorize", "meshbumpreflectcolorize1", "meshbumpspeccolorize", "meshbumpspecglowcolorize", "meshglow", "meshshieldfarseer", "planet_shim_closeup",
    "meshcollision", "meshgloss", "meshglosscolorize", "meshoccludedunit", "planet",
    "grass", "tree", "terrainmeshbump", "terrainmeshgloss", "terrainrenderbump", "terrainfogofwar", "terrainwater", "terrainlava", "terrainice", "rskinalpha", "rskinalphagloss", "rskinbumpcolorize",
    "rskinbumpreflectcolorize", "rskingloss", "rskinglosscolorize", "rskinoccludedunit"};

} // namespace

FogVals fog_vals(const DistanceFog& fog) noexcept {
    return fog.enabled ? range_vals(fog.start_distance, fog.end_distance).value_or(FogVals{}) : FogVals{};
}

FogVals effect_fog_vals(const std::optional<DistanceFog>& fog) noexcept {
    const auto own = fog ? range_vals(fog->start_distance, fog->end_distance) : std::nullopt;
    return own ? *own : range_vals(unset_start, unset_end).value_or(FogVals{});
}

FogGlobals fog_globals(const std::optional<DistanceFog>& fog) noexcept {
    if (!fog) return {};
    const FogVals vals = fog_vals(*fog);
    if (!fog->enabled || vals == FogVals{}) return {};
    return {vals, fog->color, 1.0F};
}

void SceneFogs::set(const void* scene, const FogGlobals& fog) {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.scene == scene; });
    if (found == entries_.end()) {
        entries_.push_back({scene, fog, true});
        return;
    }
    found->fog = fog;
    std::rotate(found, found + 1, entries_.end());
}

void SceneFogs::leave(const void* scene) noexcept {
    std::erase_if(entries_, [&](const Entry& entry) { return entry.scene == scene; });
}

void SceneFogs::show(const void* scene, const bool shown) noexcept {
    for (Entry& entry : entries_) {
        if (entry.scene == scene) entry.shown = shown;
    }
}

FogGlobals SceneFogs::drawn() const noexcept {
    return entries_.empty() || !entries_.back().shown ? FogGlobals{} : entries_.back().fog;
}

float fog_factor(const FogVals& vals, const float distance, const FogCurve& curve) noexcept {
    const float line = vals.x * distance + vals.y;
    if (!(curve.decay > 0.0F)) return std::clamp(line, 0.0F, 1.0F);
    // 1 - line is (distance - near) / (far - near) and x is -1 / (far - near).
    return std::min(std::exp(-curve.decay * (1.0F - line) / std::max(1.0F + curve.range_offset * vals.x, 1e-6F)), 1.0F);
}

std::array<float, 3> fogged_color(const std::array<float, 3>& color, const DistanceFog& fog, const float distance) noexcept {
    const float factor = fog_factor(fog_vals(fog), distance);
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        result[channel] = factor * color[channel] + (1.0F - factor) * fog.color[channel];
    }
    return result;
}

std::optional<DistanceFog> distance_fog(const std::span<const RawField> fields) {
    DistanceFog fog;
    float start = fog.start_distance;
    float end = fog.end_distance;
    for (const RawField& field : fields) {
        float value{};
        switch (field.id) {
        case fog_color_field_id: {
            std::array<float, 3> color{};
            for (std::size_t channel = 0; channel < 3; ++channel) {
                if (!read_float(field.bytes, channel * 4U, color[channel])) return std::nullopt;
            }
            fog.color = color;
            break;
        }
        case fog_enabled_field_id:
            if (!field.bytes.empty()) fog.enabled = std::to_integer<unsigned>(field.bytes.front()) != 0U;
            break;
        case fog_start_field_id:
            if (read_float(field.bytes, 0U, value)) start = value;
            break;
        case fog_end_field_id:
            if (read_float(field.bytes, 0U, value)) end = value;
            break;
        default: break;
        }
    }
    fog.start_distance = std::min(start, start_cap);
    fog.end_distance = std::max(fog.start_distance, end);
    return fog;
}

std::string fog_program_key(const std::string_view program) {
    std::string name(program);
    if (const auto slash = name.find_last_of("/\\"); slash != std::string::npos) name.erase(0, slash + 1);
    if (const auto dot = name.find('.'); dot != std::string::npos) name.resize(dot);
    for (char& c : name) c = static_cast<char>(core::ascii_lower(static_cast<unsigned char>(c)));
    // A project label for one form of a file stands for that file (CEM-17, CEM-19, CEM-33).
    if (name == "meshalphascrolllit") name = "meshalphascroll";
    if (name == "meshglowbrightness") name = "meshglow";
    if (name == "meshalphalit") name = "meshalpha";
    return name;
}

std::span<const std::string_view> fogged_program_names() noexcept { return fogged_programs; }

bool program_fades_to_fog(const std::string_view program) noexcept {
    const std::string name = fog_program_key(program);
    return std::find(fogged_programs.begin(), fogged_programs.end(), std::string_view(name)) != fogged_programs.end();
}

} // namespace eawr::presentation::lighting
