#pragma once
// K1202 (owner presentation choice, not retail): every native hover tooltip (a control's set_tooltip_text, drawn by the
// engine in its TooltipPanel / TooltipLabel) takes the one tooltip text factor of
// presentation/ui/tooltip_panel.hpp. Two themes carry the native tooltip: the galactic HUD's own theme (authored face, size
// and panel from the command bar) and the engine's default theme, which every other screen falls back to (menus, options,
// lobbies, the tactical HUD). Both end here for the line gap and, for the default theme, the whole look.

#include "eawr/presentation/ui/tooltip_panel.hpp"

#include <godot_cpp/classes/style_box.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <array>
#include <cstdint>

namespace eawr::presentation::godot_backend {

// The engine's own gap between the lines of a label (its Label theme value), shrunk once for a tooltip's lines.
inline void apply_tooltip_line_gap(godot::Theme* target) {
    const godot::Ref<godot::Theme> defaults = godot::ThemeDB::get_singleton()->get_default_theme();
    const std::int32_t natural = defaults.is_valid() ? defaults->get_constant("line_spacing", "Label") : 3;
    target->set_constant("line_spacing", "TooltipLabel", eawr::presentation::ui::tooltip_scaled_pixels(natural));
}

// The engine's default theme: text size (the engine's fallback size, 16 px, unscaled by resolution) and panel margins and
// line gap, each from the natural engine value. Runs once per process: the marker keeps a second call from shrinking again.
inline void shrink_default_tooltip_theme() {
    const godot::Ref<godot::Theme> defaults = godot::ThemeDB::get_singleton()->get_default_theme();
    if (defaults.is_null() || defaults->has_meta("eawr_tooltip_text_factor")) return;
    defaults->set_meta("eawr_tooltip_text_factor", eawr::presentation::ui::tooltip_text_factor);
    defaults->set_font_size("font_size", "TooltipLabel",
        eawr::presentation::ui::tooltip_scaled_pixels(godot::ThemeDB::get_singleton()->get_fallback_font_size()));
    apply_tooltip_line_gap(defaults.ptr());
    const godot::Ref<godot::StyleBox> natural = defaults->get_stylebox("panel", "TooltipPanel");
    if (natural.is_null()) return;
    godot::Ref<godot::StyleBox> panel = natural->duplicate();
    if (panel.is_null()) return;
    for (const godot::Side side : std::array<godot::Side, 4>{godot::SIDE_LEFT, godot::SIDE_TOP, godot::SIDE_RIGHT, godot::SIDE_BOTTOM})
        panel->set_content_margin(side, eawr::presentation::ui::tooltip_scaled_length(natural->get_margin(side)));
    defaults->set_stylebox("panel", "TooltipPanel", panel);
}

} // namespace eawr::presentation::godot_backend
