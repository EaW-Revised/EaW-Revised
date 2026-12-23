#include "story_text_widget.hpp"
#include "galactic_mode_internal.hpp"
#include "ui/font_provider.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/text_paragraph.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/v_box_container.hpp>

namespace eawr::presentation::godot_backend {
namespace story = sim::galactic::story;

namespace {
// The objective list's placeholder column, in reference units (UI-L1) so it keeps its place as the window changes size.
constexpr float column_units = 420.0F;
constexpr float margin_units = 24.0F;

godot::Label* add_label(godot::Control& parent, const godot::String& text, const godot::Color& colour) {
    auto* label = memnew(godot::Label);
    label->set_text(text);
    label->add_theme_color_override("font_color", colour);
    label->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    parent.add_child(label);
    return label;
}
void clear(godot::Control& parent) {
    while (parent.get_child_count() > 0) {
        auto* child = parent.get_child(0);
        parent.remove_child(child);
        child->queue_free();
    }
}
godot::Color colour_of(const std::optional<viewer::galactic::StoryTextColours::Rgb>& rgb) {
    if (!rgb) return godot::Color(1, 1, 1);
    return godot::Color((*rgb)[0] / 255.0F, (*rgb)[1] / 255.0F, (*rgb)[2] / 255.0F);
}
} // namespace

void StoryTextWidget::build(GalacticMode::State& state) {
    if (const auto constants = data::load_document(*state.filesystem, "data/xml/gameconstants.xml")) {
        reveal_rate_ = viewer::galactic::text_reveal_rate(constants.value().root);
        colours_ = viewer::galactic::StoryTextColours::load(constants.value().root);
    }
    root_ = memnew(godot::Control);
    root_->set_name("galactic_story_text"); root_->set_z_index(8);
    root_->set_anchors_and_offsets_preset(godot::Control::PRESET_FULL_RECT);
    root_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    // WGP-207: the rows' backing is the tutorial text backing component's blank texture in its colour; without the texture
    // a plain dark panel of the same opacity stands in.
    if (const auto* backing = state.command_catalog.find("tutorial_text_back")) {
        const auto tint = backing->color(data::ui::Field::color).value_or(data::ui::Rgba8{255, 255, 255, 255});
        const godot::Color modulate(tint.r / 255.0F, tint.g / 255.0F, tint.b / 255.0F, tint.a / 255.0F);
        const auto texture = state.command_texture(backing->text(data::ui::Field::blank_texture_name));
        if (texture.is_valid()) {
            auto* rect = memnew(godot::TextureRect);
            rect->set_texture(texture);
            rect->set_expand_mode(godot::TextureRect::EXPAND_IGNORE_SIZE);
            rect->set_stretch_mode(godot::TextureRect::STRETCH_SCALE);
            rect->set_modulate(modulate);
            back_ = rect;
        } else {
            auto* rect = memnew(godot::ColorRect);
            rect->set_color(godot::Color(0, 0, 0, modulate.a));
            back_ = rect;
        }
        back_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        back_->hide();
        root_->add_child(back_);
    }
    rows_ = memnew(godot::Control);
    rows_->set_anchors_and_offsets_preset(godot::Control::PRESET_FULL_RECT);
    rows_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    objectives_ = memnew(godot::VBoxContainer);
    objectives_->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    root_->add_child(rows_); root_->add_child(objectives_);
    state.hud->add_child(root_);
}

void StoryTextWidget::redraw(GalacticMode::State& state) {
    if (!text_ && !text_tried_) {
        text_tried_ = true;
        auto database = data::ui::load_language_text_database(*state.filesystem, "english");
        if (database) text_ = std::make_shared<data::ui::TextDatabase>(std::move(database).value());
    }
    const auto resolve = [&](const std::string& key) {
        const auto* value = text_ ? text_->find(key) : nullptr;
        return value ? data::ui::to_utf8(value->value) : key; // a missing id shows as itself
    };
    const auto width = state.camera.width, height = state.camera.height;
    const auto space = presentation::ui::reference_space({width, height});
    const bool cinematic = state.story_hud.letterbox_on();
    const auto* text_style = state.command_catalog.find("tutorial_text");
    const auto* backing = state.command_catalog.find("tutorial_text_back");
    const auto line_size = text_style ? text_style->vec2(data::ui::Field::size) : std::nullopt;
    const auto back_size = backing ? backing->vec2(data::ui::Field::size) : std::nullopt;
    // Without the authored components there is no row height or width to lay the text out with: no rows are drawn.
    const bool rows_drawn = line_size && back_size && state.hud_fonts && space.scale > 0.0;
    const auto text_offset = text_style ? text_style->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{}) : data::ui::Vec2{};
    const viewer::galactic::StoryTextMetrics metrics{line_size ? line_size->y : 0.0, back_size ? back_size->x : 0.0,
        text_offset.x, text_offset.y};
    // The signature of what would be drawn: the rows are rebuilt only when it changes.
    const std::string layout = std::to_string(width) + "x" + std::to_string(height) + (cinematic ? "c" : "");
    std::string signature = layout + ";";
    if (model_.objectives_visible()) for (const auto& row : model_.objectives())
        signature += "O" + std::to_string(row.number) + ":" + std::to_string(static_cast<int>(row.status)) + ":" + row.text_id + ";";
    for (const auto& line : model_.lines()) signature += "L" + std::to_string(line.identity) + ";";
    const float wall_now = static_cast<float>(godot::Time::get_singleton()->get_ticks_msec()) / 1000.0F;
    if (signature != drawn_) {
        const bool resized = drawn_.substr(0, drawn_.find(';')) != layout;
        drawn_ = std::move(signature);
        clear(*objectives_); clear(*rows_);
        // The objective list: placeholder chrome in the top-right corner.
        const auto objective_pixels = std::max(1, presentation::ui::font_pixel_height(8, height));
        const auto column = static_cast<float>(column_units * space.scale), margin = static_cast<float>(margin_units * space.scale);
        objectives_->set_position({static_cast<float>(width) - column - margin, 4.0F * margin});
        objectives_->set_size({column, 0.0F});
        if (model_.objectives_visible()) for (const auto& row : model_.objectives()) {
            using Status = story::ObjectiveStatus;
            const auto colour = row.status == Status::complete ? godot::Color(0.5F, 0.5F, 0.5F)
                : row.status == Status::failed ? godot::Color(1.0F, 0.0F, 0.0F) : godot::Color(1, 1, 1);
            auto* label = add_label(*objectives_, godot::String::utf8((std::to_string(row.number) + ". " + resolve(row.text_id)).c_str()), colour);
            label->set_custom_minimum_size({column, 0});
            label->set_autowrap_mode(godot::TextServer::AUTOWRAP_WORD_SMART);
            label->add_theme_font_size_override("font_size", objective_pixels);
        }
        auto previous = std::move(revealed_);
        revealed_.clear();
        if (rows_drawn) {
            const auto face = state.hud_fonts->resolve({std::string(text_style->text(data::ui::Field::font_name)),
                text_style->integer(data::ui::Field::font_point_size).value_or(0)}, "english");
            const auto font = state.hud_fonts->font(face);
            const int pixels = std::max(1, presentation::ui::font_pixel_height(face.point_size, height));
            const bool outline = text_style->flag(data::ui::Field::text_outline);
            const auto wrap = viewer::galactic::story_text_placement(metrics, space.scale, width, cinematic, 0).wrap;
            std::size_t row = 0;
            std::vector<std::pair<godot::Label*, std::size_t>> placed;
            for (const auto& line : model_.lines()) {
                RevealedText shown;
                shown.identity = line.identity;
                const auto old = std::find_if(previous.begin(), previous.end(), [&](const auto& kept) { return kept.identity == line.identity; });
                if (old != previous.end() && !resized) {
                    shown.reveal = std::move(old->reveal);
                    shown.text = std::move(old->text);
                } else {
                    // Wrap the whole text first, so a row never changes as its revealed prefix grows. A line laid out again
                    // for a new window size shows in full.
                    // WST-48 position 3: the text's %s takes the named object type's name (its Text_ID text).
                    const auto text = godot::String::utf8(viewer::galactic::story_text_shown(line.text_id, line.variable, resolve,
                        [&](std::string_view type_name) -> std::optional<std::string> {
                            if (!state.audio_catalog) return std::nullopt;
                            const auto type = state.audio_catalog->resolve(type_name, data::Category::game_object);
                            if (!type) return std::nullopt;
                            const auto* field = type.value().value("Text_ID");
                            return field ? std::optional<std::string>(field->value.raw_text) : std::nullopt;
                        },
                        [&](std::string_view key) { const auto* value = text_ ? text_->find(std::string(key)) : nullptr; return value ? data::ui::to_utf8(value->value) : std::string{}; }).c_str());
                    godot::Ref<godot::TextParagraph> paragraph;
                    paragraph.instantiate();
                    paragraph->set_width(static_cast<float>(wrap));
                    paragraph->set_break_flags(godot::TextServer::BREAK_MANDATORY | godot::TextServer::BREAK_WORD_BOUND
                        | godot::TextServer::BREAK_ADAPTIVE);
                    paragraph->add_string(text, font, pixels);
                    std::vector<std::size_t> lengths;
                    for (int i = 0; i < paragraph->get_line_count(); ++i) {
                        const auto range = paragraph->get_line_range(i);
                        auto wrapped = text.substr(range.x, range.y - range.x);
                        // The explicit row already supplies the line break.
                        while (wrapped.ends_with("\n") || wrapped.ends_with("\r")) wrapped = wrapped.substr(0, wrapped.length() - 1);
                        lengths.push_back(viewer::galactic::wide_length({wrapped.ptr(), static_cast<std::size_t>(wrapped.length())}));
                        shown.text.push_back(std::move(wrapped));
                    }
                    shown.reveal.begin(lengths, line.teletype && reveal_rate_.has_value() && old == previous.end(), wall_now);
                }
                const auto colour = colour_of(colours_.of(line));
                for (const auto& text : shown.text) {
                    auto* label = add_label(*rows_, text, colour);
                    label->add_theme_font_override("font", font);
                    label->add_theme_font_size_override("font_size", pixels);
                    if (outline) {
                        label->add_theme_color_override("font_outline_color", godot::Color(0, 0, 0));
                        label->add_theme_constant_override("outline_size", 1);
                    }
                    label->set_vertical_alignment(godot::VERTICAL_ALIGNMENT_CENTER);
                    label->set_autowrap_mode(godot::TextServer::AUTOWRAP_OFF);
                    shown.labels.push_back(label);
                    placed.emplace_back(label, row++);
                }
                revealed_.push_back(std::move(shown));
            }
            const auto at = viewer::galactic::story_text_placement(metrics, space.scale, width, cinematic, row);
            for (const auto& [label, index] : placed) {
                label->set_position({static_cast<float>(at.left),
                    static_cast<float>(at.first_centre + at.step * static_cast<double>(index) - at.step / 2.0)});
                label->set_size({static_cast<float>(at.wrap), static_cast<float>(at.step)});
            }
            if (back_) {
                back_->set_position({static_cast<float>(at.back_left), static_cast<float>(at.back_top)});
                back_->set_size({static_cast<float>(at.back_width), static_cast<float>(at.back_height)});
                back_->set_visible(row > 0);
            }
        } else if (back_) {
            back_->hide();
        }
    }
    for (auto& shown : revealed_) {
        if (reveal_rate_) shown.reveal.advance(wall_now, *reveal_rate_);
        for (std::size_t i = 0; i < shown.labels.size(); ++i) {
            const auto& text = shown.text[i];
            shown.labels[i]->set_visible_characters(static_cast<int>(viewer::galactic::wide_prefix(
                {text.ptr(), static_cast<std::size_t>(text.length())}, shown.reveal.visible(i))));
        }
    }
}

void StoryTextWidget::reset() {
    model_ = {};
    cursor_ = 0; ticks_ = 0;
    drawn_.clear();
    revealed_.clear();
    if (objectives_) clear(*objectives_);
    if (rows_) clear(*rows_);
    if (back_) back_->hide();
}

void StoryTextWidget::service(GalacticMode::State& state) {
    if (!state.game || !state.galaxy || !state.hud) return;
    if (!root_) build(state);
    const auto published = state.game->story_presentation_after(cursor_, sim::SeatId{state.galaxy->local.seat});
    if (published.incomplete) {
        // The feed dropped events this reader had not seen: rebuild the objective list from the published state and skip
        // the events (the state already includes them).
        model_.resync(published.objectives.value_or(story::GoalsState{}));
    } else {
        for (const auto& row : published.events) {
            cursor_ = row.cursor;
            static_cast<void>(model_.apply(row.event));
        }
    }
    cursor_ = std::max(cursor_, published.through);
    const auto now = godot::Time::get_singleton()->get_ticks_msec();
    model_.advance(ticks_ ? static_cast<double>(now - ticks_) / 1000.0 : 0.0);
    ticks_ = now;
    redraw(state);
}

void service_story_text(GalacticMode::State& state) {
    if (!state.story_text) state.story_text = std::make_unique<StoryTextWidget>();
    state.story_text->service(state);
}
} // namespace eawr::presentation::godot_backend
