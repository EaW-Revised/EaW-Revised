#include "ui/objective_panel.hpp"

#include "eawr/presentation/ui/fonts.hpp"

#include <godot_cpp/classes/image.hpp>

#include <algorithm>
#include <cmath>

namespace eawr::presentation::godot_backend {

using namespace godot;
namespace model = presentation::ui;

EawrObjectivePanel::EawrObjectivePanel() {
    set_mouse_filter(MOUSE_FILTER_IGNORE);
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
}

void EawrObjectivePanel::setup(Setup setup) {
    setup_ = std::move(setup);
    queue_redraw();
}

void EawrObjectivePanel::show_objectives(std::string header, std::vector<std::string> lines) {
    if (header == header_ && lines == lines_) return;
    header_ = std::move(header);
    lines_ = std::move(lines);
    queue_redraw();
}

void EawrObjectivePanel::set_shown(const bool shown) {
    if (shown == shown_) return;
    shown_ = shown;
    queue_redraw();
}

namespace {

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

Color colour_of(const data::ui::Rgba8& c) { return Color(c.r / 255.0F, c.g / 255.0F, c.b / 255.0F, c.a / 255.0F); }

KitTextStyle text_style(const model::HudShellText& look, const Ref<Font>& font,
                        const std::function<model::TextCell(std::int32_t)>& cell, const int pixels) {
    KitTextStyle style;
    style.font = font;
    style.size = pixels;
    style.top = style.bottom = colour_of(look.colour);
    style.outline = look.outline;
    style.emboss = look.emboss;
    if (cell) {
        const model::TextCell metrics = cell(pixels);
        style.cell_ascent = metrics.ascent;
        style.cell_descent = metrics.descent;
    }
    return style;
}

} // namespace

std::string EawrObjectivePanel::report_json() const {
    std::string out = "{\"header\": " + quoted(header_) + ", \"lines\": [";
    for (std::size_t at = 0; at < lines_.size(); ++at) out += (at ? ", " : "") + quoted(lines_[at]);
    out += std::string("], \"shown\": ") + (shown_ ? "true" : "false") + ", \"rect\": [" + std::to_string(drawn_.position.x) + ", "
        + std::to_string(drawn_.position.y) + ", " + std::to_string(drawn_.size.x) + ", " + std::to_string(drawn_.size.y) + "]}";
    return out;
}

void EawrObjectivePanel::_draw() {
    drawn_ = Rect2();
    if (!shown_ || lines_.empty() || !setup_.space || !setup_.texture) return;
    const model::ReferenceSpace space = setup_.space();
    const auto& style = setup_.style;
    const double unit = static_cast<double>(space.viewport.height) / 768.0;
    const int header_pixels = model::font_pixels({style.header.point_size, false, 1.0}, model::font_screen_height(space)).glyph_height;
    const int line_pixels = model::font_pixels({style.line.point_size, false, 1.0}, model::font_screen_height(space)).glyph_height;
    const double margin = static_cast<double>(style.offset.x) * unit;
    // Wrap every line to the panel's inner width and count the rows it takes; the line height is the authored one.
    const double inner_width = static_cast<double>(style.size.x) * unit - margin * 2.0;
    int rows = 0;
    std::vector<int> row_counts;
    for (const std::string& line : lines_) {
        int count = 1;
        if (setup_.line_font.is_valid() && inner_width > 0.0) {
            const Vector2 measured = setup_.line_font->get_multiline_string_size(String::utf8(line.c_str()),
                HORIZONTAL_ALIGNMENT_LEFT, static_cast<float>(inner_width), line_pixels);
            const float height = setup_.line_font->get_height(line_pixels);
            if (height > 0.0F) count = std::max(1, static_cast<int>(std::lround(measured.y / height)));
        }
        row_counts.push_back(count);
        rows += count;
    }
    const float panel_units = model::objective_panel_height(style, rows);
    const model::ObjectiveRect rect = model::objective_panel_rect(style, panel_units, space);
    drawn_ = Rect2(static_cast<float>(rect.x), static_cast<float>(rect.y), static_cast<float>(rect.width),
                   static_cast<float>(rect.height));
    // The frame is a thin edge in the colour of the authored frame art's centre (the art itself is a filled panel, as the
    // shared hover label reads it: GHUD-S72), drawn around the backdrop's tinted fill.
    if (!edge_read_) {
        edge_read_ = true;
        const Ref<Texture2D> frame = style.frame_texture.empty() ? Ref<Texture2D>() : setup_.texture(style.frame_texture);
        const Ref<Image> image = frame.is_valid() ? frame->get_image() : Ref<Image>();
        if (image.is_valid() && !image->is_empty()) edge_ = image->get_pixel(image->get_width() / 2, image->get_height() / 2);
    }
    if (const Ref<Texture2D> back = style.back_texture.empty() ? Ref<Texture2D>() : setup_.texture(style.back_texture);
        back.is_valid())
        draw_texture_rect(back, drawn_, false, colour_of(style.back_colour));
    if (edge_.a > 0.0F) draw_rect(drawn_.grow(1.0F), edge_, false, std::max(1.0F, static_cast<float>(unit)));
    // The header on the first line, the divider art under it, then the wrapped lines.
    double y = rect.y + static_cast<double>(style.offset.y) * unit;
    const double header_height = static_cast<double>(style.header_size.y) * unit;
    header_text_.draw(*this, text_style(style.header, setup_.header_font, setup_.header_cell, header_pixels), String::utf8(header_.c_str()),
        Rect2(static_cast<float>(rect.x + margin), static_cast<float>(y), static_cast<float>(inner_width), static_cast<float>(header_height)),
        HORIZONTAL_ALIGNMENT_LEFT, true, false, static_cast<float>(unit), 1.0F);
    y += header_height;
    if (const Ref<Texture2D> divider = setup_.texture(std::string(model::objective_divider_texture)); divider.is_valid())
        draw_texture_rect(divider, Rect2(static_cast<float>(rect.x + margin), static_cast<float>(y),
            static_cast<float>(inner_width), static_cast<float>(divider->get_height() * unit)), false);
    y += static_cast<double>(style.header_size.x) * unit;
    while (line_texts_.size() < lines_.size()) line_texts_.push_back(std::make_unique<KitText>());
    for (std::size_t at = 0; at < lines_.size(); ++at) {
        const double height = static_cast<double>(style.line_size.y) * unit * row_counts[at];
        line_texts_[at]->draw(*this, text_style(style.line, setup_.line_font, setup_.line_cell, line_pixels),
            String::utf8(lines_[at].c_str()),
            Rect2(static_cast<float>(rect.x + margin), static_cast<float>(y), static_cast<float>(inner_width), static_cast<float>(height)),
            HORIZONTAL_ALIGNMENT_LEFT, false, true, static_cast<float>(unit), 1.0F);
        y += height;
    }
}

} // namespace eawr::presentation::godot_backend
