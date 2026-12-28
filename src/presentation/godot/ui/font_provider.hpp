#pragma once

// Godot fonts for the UI layer (docs/ui/ui-layer.md section 3.1, ticket UI-05
// #191). Cached EmpireAtWar faces become FontFiles built in memory from the
// cache bytes, other faces SystemFonts, and the end of the UI-F3 chain the
// engine's fallback font. Faces are resolved by presentation::ui::resolve_font.

#include "eawr/presentation/ui/fonts.hpp"

#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/font_file.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/system_font.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

// A text button face laid out the way the original's text builder does for a bold request (GHUD-S66): plain hinted
// glyphs, one pixel more per character advance on a lighter face, and no growth in height. `smear` says the ink is
// drawn twice, one pixel apart (presentation::ui::text_passes), which is how the weight arrives.
struct RetailText final {
    godot::Ref<godot::Font> font;
    bool smear{};
    // SGC-17: whole-pixel advances by glyph at the drawn size; empty or null keeps the font's own.
    std::shared_ptr<const std::vector<std::uint8_t>> widths{};
};

class FontProvider final {
public:
    // Loads every cached face into a FontFile. A face the engine cannot read
    // leaves the cache with one EAWR-UI-0402 warning, so UI-F3 falls past it.
    explicit FontProvider(presentation::ui::FontCache cache);

    [[nodiscard]] const presentation::ui::FontCache& cache() const noexcept { return cache_; }
    // The platform's font families, as the system probe of UI-F3 sees them.
    [[nodiscard]] const std::vector<std::string>& system_families() const noexcept { return system_families_; }

    [[nodiscard]] presentation::ui::ResolvedFont resolve(const presentation::ui::FontRequest& request,
                                                         std::string_view language) const;
    // The engine font of a resolved face; never null.
    [[nodiscard]] godot::Ref<godot::Font> font(const presentation::ui::ResolvedFont& resolved, bool bold = false);
    // GHUD-S66: opt-in command text, with integer glyph advances and a bold
    // request. Other screens keep font() and their existing raster settings.
    [[nodiscard]] godot::Ref<godot::Font> command_font(const presentation::ui::ResolvedFont& resolved, int pixels);
    // GPI-11: command_font as the original rasterises it: a system face also has no smoothing and hinted whole-pixel
    // advances up to 17 pixels (Arial's own smoothing table starts at 18). Cached faces are command_font's.
    [[nodiscard]] godot::Ref<godot::Font> gdi_font(const presentation::ui::ResolvedFont& resolved, int pixels);
    // GHUD-S66: the face of a text button line that is drawn with draw_retail_text.
    [[nodiscard]] RetailText retail_text(const presentation::ui::ResolvedFont& resolved, int pixels);
    // SGC-17: the device widths of a system face's bold request at `pixels`, or null (a cached face, no such table).
    [[nodiscard]] std::shared_ptr<const std::vector<std::uint8_t>> device_widths(
        const presentation::ui::ResolvedFont& resolved, int pixels);
    // TCR-07: the size Windows gives the bold request of a face for a line cell of that height (presentation::ui::device_size).
    [[nodiscard]] std::optional<presentation::ui::DeviceSize> device_size(
        const presentation::ui::ResolvedFont& resolved, int cell_height, int average = 0) const;
    // The FontFile of a cached face, or null.
    [[nodiscard]] godot::Ref<godot::FontFile> cached_font(std::string_view face) const;

private:
    presentation::ui::FontCache cache_;
    std::map<std::string, godot::Ref<godot::FontFile>> files_;
    std::vector<std::string> system_families_;
    std::map<std::string, godot::Ref<godot::SystemFont>> system_fonts_;
    std::map<std::string, godot::Ref<godot::Font>> command_fonts_;
    std::map<std::string, godot::Ref<godot::Font>> gdi_fonts_;
    std::map<std::string, RetailText> retail_texts_;
    std::map<std::string, std::shared_ptr<const std::vector<std::uint8_t>>> device_widths_;
    // The file of a system face's bold request; empty when there is none.
    [[nodiscard]] godot::PackedByteArray bold_file(const presentation::ui::ResolvedFont& resolved) const;
    [[nodiscard]] godot::Ref<godot::FontFile> command_file(const presentation::ui::CachedFace& cached) const;
};

// The advance width of a line as draw_retail_text places it.
[[nodiscard]] double retail_text_width(const RetailText& retail, int pixels, const godot::String& text);

// Draws one line of `text` from `baseline` (its left end on the baseline) through presentation::ui::text_passes:
// the outline colour on every pixel neighbour of the ink first, then the ink (twice, a pixel apart, when `retail.smear`).
// The glyphs stay pixel aligned, so the outline is a solid one pixel ring all round.
void draw_retail_text(godot::CanvasItem& item, const RetailText& retail, int pixels, const godot::String& text,
                      godot::Vector2 baseline, const godot::Color& ink, bool outline, const godot::Color& outline_colour);

} // namespace eawr::presentation::godot_backend
