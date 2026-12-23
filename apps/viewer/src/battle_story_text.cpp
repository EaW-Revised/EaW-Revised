#include "battle_story_text.hpp"

#include "eawr/data/xml.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/text_paragraph.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/string.hpp>

#include <algorithm>
#include <functional>

namespace eawr::presentation::godot_backend {
namespace {
void clear(godot::Control& parent) {
    for (int i = parent.get_child_count() - 1; i >= 0; --i) {
        auto* child = parent.get_child(i);
        parent.remove_child(child);
        child->queue_free();
    }
}
godot::Label* add_label(godot::Control& parent, const godot::String& text, const godot::Color& colour) {
    auto* label = memnew(godot::Label);
    label->set_text(text);
    label->add_theme_color_override("font_color", colour);
    label->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    parent.add_child(label);
    return label;
}
std::u16string utf16(const std::string& text) {
    const auto wide = godot::String::utf8(text.c_str());
    std::u16string out;
    for (std::int64_t i = 0; i < wide.length(); ++i) {
        auto c = static_cast<char32_t>(wide[i]);
        if (c > 0xffff) {
            c -= 0x10000;
            out.push_back(static_cast<char16_t>(0xd800 + (c >> 10)));
            out.push_back(static_cast<char16_t>(0xdc00 + (c & 0x3ff)));
        } else out.push_back(static_cast<char16_t>(c));
    }
    return out;
}
godot::TextureRect* add_picture(godot::Control& parent, const godot::Ref<godot::Texture2D>& texture, const godot::Vector2 centre,
                                const godot::Vector2 size, const godot::Color& colour) {
    auto* picture = memnew(godot::TextureRect);
    picture->set_texture(texture);
    picture->set_expand_mode(godot::TextureRect::EXPAND_IGNORE_SIZE);
    picture->set_stretch_mode(godot::TextureRect::STRETCH_SCALE);
    picture->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    picture->set_modulate(colour);
    picture->set_position(centre - size / 2.0F);
    picture->set_size(size);
    parent.add_child(picture);
    return picture;
}

// WGP-209..212: the objective list as the command bar's objective panel.
void draw_objectives(godot::Control& parent, const TacticalHud::ObjectivePanelLook& look,
                     const std::vector<sim::galactic::story::Objective>& objectives,
                     const std::function<std::string(const std::string&)>& resolve, const presentation::ui::ReferenceSpace& space) {
    namespace vg = viewer::galactic;
    const auto width = static_cast<double>(space.viewport.width), height = static_cast<double>(space.viewport.height);
    vg::ObjectivePanelMetrics metrics{look.anchor_x, look.anchor_y, look.width, look.pad_x, look.pad_y, look.header_row,
        look.header_gap, look.row, look.wrap, look.icon};
    if (look.wide_anchor && height > 0.0 && width / height >= 1.75) { // WGP-211
        metrics.anchor_x = (*look.wide_anchor)[0];
        metrics.anchor_y = (*look.wide_anchor)[1];
    }
    std::vector<vg::ObjectivePanelRow> rows;
    for (const auto& objective : objectives)
        rows.push_back({objective.number, objective.status, objective.suggestion, utf16(resolve(objective.text_id))});
    const auto panel = vg::objective_panel_placement(metrics, rows, utf16(resolve("TEXT_TEST_BATTLE_INFO_HEADER")),
        utf16(resolve("TEXT_TEST_OBJECTIVE_HEADER")), space.scale, width, height);
    if (panel.items.empty()) return;
    const godot::Vector2 back_size(static_cast<float>(panel.back_width), static_cast<float>(panel.back_height));
    const godot::Vector2 back_centre(static_cast<float>(panel.back_left) + back_size.x / 2.0F, static_cast<float>(panel.back_top) + back_size.y / 2.0F);
    if (look.back.is_valid()) add_picture(parent, look.back, back_centre, back_size, look.back_colour);
    else {
        auto* rect = memnew(godot::ColorRect);
        rect->set_color(godot::Color(0, 0, 0, look.back_colour.a));
        rect->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        rect->set_position(back_centre - back_size / 2.0F);
        rect->set_size(back_size);
        parent.add_child(rect);
    }
    const auto font_height = presentation::ui::font_screen_height(space);
    const auto scale = static_cast<float>(space.scale);
    using Kind = vg::ObjectivePanelItem::Kind;
    using Tone = vg::ObjectivePanelItem::Tone;
    for (const auto& item : panel.items) {
        const godot::Vector2 at(static_cast<float>(item.x), static_cast<float>(item.y));
        if (item.kind == Kind::divider) {
            if (look.divider.is_valid())
                add_picture(parent, look.divider, at, godot::Vector2(static_cast<float>(look.divider->get_width()),
                    static_cast<float>(look.divider->get_height())) * scale, godot::Color(1, 1, 1));
            continue;
        }
        if (item.kind == Kind::complete_icon || item.kind == Kind::failed_icon) {
            const auto& texture = item.kind == Kind::complete_icon ? look.complete_icon : look.failed_icon;
            if (texture.is_valid())
                add_picture(parent, texture, at, godot::Vector2(static_cast<float>(look.icon), static_cast<float>(look.icon)) * scale,
                    godot::Color(1, 1, 1));
            continue;
        }
        const bool header = item.kind == Kind::header;
        const auto colour = header ? look.header_colour
            : item.tone == Tone::failed ? look.failed_colour : item.tone == Tone::complete ? look.complete_colour : look.text_colour;
        auto* label = add_label(parent, godot::String::utf16(item.text.data(), static_cast<std::int64_t>(item.text.size())), colour);
        label->add_theme_font_override("font", header ? look.header_font : look.text_font);
        label->add_theme_font_size_override("font_size", std::max(1, presentation::ui::font_pixel_height(
            header ? look.header_face.point_size : look.text_face.point_size, font_height)));
        if (header ? look.header_outline : look.text_outline) {
            label->add_theme_color_override("font_outline_color", godot::Color(0, 0, 0));
            label->add_theme_constant_override("outline_size", 1);
        }
        label->set_vertical_alignment(godot::VERTICAL_ALIGNMENT_CENTER);
        const auto row = static_cast<float>((header ? look.header_row : look.row) * space.scale);
        label->set_position({at.x, at.y - row / 2.0F});
        label->set_size({static_cast<float>(look.width * space.scale), row});
    }
}
} // namespace

void BattleStoryText::apply(const sim::galactic::story::PresentationEvent& event) { static_cast<void>(model_.apply(event)); }

void BattleStoryText::service(godot::Node& host, const TacticalHud& hud, const double seconds, const Frame& frame) {
    const std::function<std::string(const std::string&)> resolve = [&hud](const std::string& id) { return hud.localized_text(id, id); };
    if (!layer_) {
        layer_ = memnew(godot::CanvasLayer);
        layer_->set_layer(30);
        host.add_child(layer_);
        objectives_ = memnew(godot::Control);
        objectives_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        layer_->add_child(objectives_);
        rows_ = memnew(godot::Control);
        rows_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        layer_->add_child(rows_);
    }
    // WGP-207: the backing is the look's blank texture in its colour, or a plain dark panel of the same opacity.
    if (!back_ && frame.look) {
        if (frame.look->back.is_valid()) {
            auto* rect = memnew(godot::TextureRect);
            rect->set_texture(frame.look->back);
            rect->set_expand_mode(godot::TextureRect::EXPAND_IGNORE_SIZE);
            rect->set_stretch_mode(godot::TextureRect::STRETCH_SCALE);
            rect->set_modulate(frame.look->back_colour);
            back_ = rect;
        } else {
            auto* rect = memnew(godot::ColorRect);
            rect->set_color(godot::Color(0, 0, 0, frame.look->back_colour.a));
            back_ = rect;
        }
        back_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        back_->hide();
        layer_->add_child(back_);
        layer_->move_child(back_, 0);
    }
    model_.advance(seconds);
    const auto width = frame.space.viewport.width, height = frame.space.viewport.height;
    // WGP-212: the objective list shows while the story shows it and the holocron has not hidden it, and not while a cinematic
    // holds the screen.
    const bool objectives = frame.objectives && shown_ && model_.objectives_visible() && !frame.cinematic;
    std::string signature = std::to_string(width) + "x" + std::to_string(height) + (frame.cinematic ? "c;" : ";");
    if (objectives) for (const auto& row : model_.objectives())
        signature += "O" + std::to_string(row.number) + ":" + std::to_string(static_cast<int>(row.status)) + ":" + row.text_id + ";";
    for (const auto& line : model_.lines()) signature += "L" + std::to_string(line.identity) + ";";
    const float wall_now = static_cast<float>(godot::Time::get_singleton()->get_ticks_msec()) / 1000.0F;
    if (signature == drawn_) { advance_reveal(frame, wall_now); return; }
    const bool resized = drawn_.substr(0, drawn_.find(';')) != signature.substr(0, signature.find(';'));
    drawn_ = std::move(signature);
    clear(*objectives_);
    clear(*rows_);
    auto previous = std::move(revealed_);
    revealed_.clear();
    const auto font_height = presentation::ui::font_screen_height(frame.space);
    if (objectives) draw_objectives(*objectives_, *frame.objectives, model_.objectives(), resolve, frame.space);
    if (!frame.look || !(frame.space.scale > 0.0)) {
        if (back_) back_->hide();
        return;
    }
    const auto& look = *frame.look;
    const viewer::galactic::StoryTextMetrics metrics{look.line_height, look.back_width, look.text_offset_x, look.text_offset_y};
    const int pixels = std::max(1, presentation::ui::font_pixel_height(look.face.point_size, font_height));
    const auto wrap = viewer::galactic::story_text_placement(metrics, frame.space.scale, width, frame.cinematic, 0).wrap;
    std::vector<godot::Label*> placed;
    for (const auto& line : model_.lines()) {
        const auto rgb = frame.colours ? frame.colours->of(line) : std::nullopt;
        const auto colour = rgb ? godot::Color((*rgb)[0] / 255.0F, (*rgb)[1] / 255.0F, (*rgb)[2] / 255.0F) : godot::Color(1, 1, 1);
        RevealedText shown;
        shown.identity = line.identity;
        const auto old = std::find_if(previous.begin(), previous.end(), [&](const auto& kept) { return kept.identity == line.identity; });
        if (old != previous.end() && !resized) {
            shown.reveal = std::move(old->reveal);
            shown.text = std::move(old->text);
        } else {
            // WGP-197: the whole text is wrapped first, so a row never changes as its revealed part grows. A line laid out
            // again for a new window size shows in full.
            // WST-48 position 3: the text's %s takes the named object type's name, as in the galaxy.
            const auto text_id_of = [&](std::string_view type) -> std::optional<std::string> {
                if (!frame.catalog) return std::nullopt;
                const auto found = frame.catalog->resolve(type, data::Category::game_object);
                if (!found) return std::nullopt;
                const auto* field = found.value().value("Text_ID");
                return field ? std::optional<std::string>(field->value.raw_text) : std::nullopt;
            };
            const auto text = godot::String::utf8(viewer::galactic::story_text_shown(line.text_id, line.variable, resolve, text_id_of,
                [&](std::string_view key) { return resolve(std::string(key)); }).c_str());
            godot::Ref<godot::TextParagraph> paragraph;
            paragraph.instantiate();
            paragraph->set_width(static_cast<float>(wrap));
            paragraph->set_break_flags(godot::TextServer::BREAK_MANDATORY | godot::TextServer::BREAK_WORD_BOUND
                | godot::TextServer::BREAK_ADAPTIVE);
            paragraph->add_string(text, look.font, pixels);
            std::vector<std::size_t> lengths;
            for (int i = 0; i < paragraph->get_line_count(); ++i) {
                const auto range = paragraph->get_line_range(i);
                auto wrapped = text.substr(range.x, range.y - range.x);
                while (wrapped.ends_with("\n") || wrapped.ends_with("\r")) wrapped = wrapped.substr(0, wrapped.length() - 1);
                lengths.push_back(viewer::galactic::wide_length({wrapped.ptr(), static_cast<std::size_t>(wrapped.length())}));
                shown.text.push_back(std::move(wrapped));
            }
            shown.reveal.begin(lengths, line.teletype && frame.reveal_rate && old == previous.end(), wall_now);
        }
        for (const auto& wrapped : shown.text) {
            auto* label = add_label(*rows_, wrapped, colour);
            label->add_theme_font_override("font", look.font);
            label->add_theme_font_size_override("font_size", pixels);
            if (look.outline) {
                label->add_theme_color_override("font_outline_color", godot::Color(0, 0, 0));
                label->add_theme_constant_override("outline_size", 1);
            }
            label->set_vertical_alignment(godot::VERTICAL_ALIGNMENT_CENTER);
            label->set_autowrap_mode(godot::TextServer::AUTOWRAP_OFF);
            shown.labels.push_back(label);
            placed.push_back(label);
        }
        revealed_.push_back(std::move(shown));
    }
    const auto at = viewer::galactic::story_text_placement(metrics, frame.space.scale, width, frame.cinematic, placed.size());
    for (std::size_t index = 0; index < placed.size(); ++index) {
        placed[index]->set_position({static_cast<float>(at.left),
            static_cast<float>(at.first_centre + at.step * static_cast<double>(index) - at.step / 2.0)});
        placed[index]->set_size({static_cast<float>(at.wrap), static_cast<float>(at.step)});
    }
    if (back_) {
        back_->set_position({static_cast<float>(at.back_left), static_cast<float>(at.back_top)});
        back_->set_size({static_cast<float>(at.back_width), static_cast<float>(at.back_height)});
        back_->set_visible(!placed.empty());
    }
    advance_reveal(frame, wall_now);
}

void BattleStoryText::advance_reveal(const Frame& frame, const float wall_now) {
    for (auto& shown : revealed_) {
        if (frame.reveal_rate) shown.reveal.advance(wall_now, *frame.reveal_rate);
        for (std::size_t i = 0; i < shown.labels.size(); ++i) {
            const auto& text = shown.text[i];
            shown.labels[i]->set_visible_characters(static_cast<int>(viewer::galactic::wide_prefix(
                {text.ptr(), static_cast<std::size_t>(text.length())}, shown.reveal.visible(i))));
        }
    }
}

} // namespace eawr::presentation::godot_backend
