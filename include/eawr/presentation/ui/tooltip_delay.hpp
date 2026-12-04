#pragma once
// GameConstants `Tooltip_Delay`: the pointer tooltip delay in signed milliseconds, the one reader every viewer tooltip
// surface uses (the menus via the Godot `gui/timers/tooltip_delay_sec` project setting, the galactic HUD's own hover gates).
// GHUD-S72 / WGUI-40: a nonpositive delay admits the tooltip at once. GHUD-S89 (debug build constants reset): the engine
// sets the constant to 500 ms before the XML loads, so an absent tag keeps 500; the viewer also keeps 500 for a malformed
// or out-of-range value instead of failing the screen.

#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"

#include <charconv>
#include <cstdint>
#include <string_view>
#include <system_error>

namespace eawr::presentation::ui {

// GHUD-S89 / WGC-05: the debug build's constants-reset value, kept when the tag is absent or malformed.
inline constexpr std::int32_t tooltip_delay_reset_ms = 500;

// The authored text of `Tooltip_Delay`: one signed 32-bit integer, surrounding whitespace allowed.
[[nodiscard]] inline std::int32_t tooltip_delay_ms(std::string_view text) noexcept {
    text = core::trim_view(text, core::xml_whitespace);
    if (text.size() > 1 && text.front() == '+' && text[1] != '-') text.remove_prefix(1);
    std::int32_t value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return tooltip_delay_reset_ms;
    return value;
}

// The one tag-name match every reader uses (case-insensitive, like the other GameConstants lookups).
[[nodiscard]] constexpr bool is_tooltip_delay_tag(const std::string_view name) noexcept {
    return core::iequals(name, "Tooltip_Delay");
}

// The value from the root of the effective GameConstants.xml; the reset value when the tag is absent.
[[nodiscard]] inline std::int32_t tooltip_delay_ms(const data::XmlNode& game_constants_root) noexcept {
    for (const auto& node : game_constants_root.children)
        if (is_tooltip_delay_tag(node.name)) return tooltip_delay_ms(node.raw_text);
    return tooltip_delay_reset_ms;
}

// The gate the hover timers compare against: nonpositive admits at once.
[[nodiscard]] constexpr std::uint64_t tooltip_delay_gate_ms(const std::int32_t delay_ms) noexcept {
    return delay_ms > 0 ? static_cast<std::uint64_t>(delay_ms) : 0U;
}

[[nodiscard]] constexpr std::int32_t selected_tooltip_delay_ms(const std::int32_t authored_ms, const bool enabled) noexcept {
    return enabled ? authored_ms : 0;
}

// The Godot `gui/timers/tooltip_delay_sec` value.
[[nodiscard]] constexpr double tooltip_delay_seconds(const std::int32_t delay_ms) noexcept {
    return static_cast<double>(tooltip_delay_gate_ms(delay_ms)) / 1000.0;
}

} // namespace eawr::presentation::ui
