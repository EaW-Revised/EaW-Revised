#pragma once

// The battle's advisor popup (WGUI-66..69, WGUI-115): the galaxy popup's construction (the authored `help_back` frame,
// CARD-19, and the help text style) at the tactical advisor point. Its lines come from battle scripts' Game_Message.

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/advisor_queue.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "ui/font_provider.hpp"
#include "unit_cards_view.hpp"

#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/polygon2d.hpp>
#include <godot_cpp/classes/texture_rect.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend {

class AdvisorPopup final {
public:
    // `texture(name)` answers a command-bar texture.
    template <class Textures>
    void build(godot::Control& hud, const data::ui::CommandBarCatalog& catalog, const Textures& texture,
        FontProvider& fonts, const std::string_view language) {
        const auto* back = catalog.find("help_back");
        int layer = 1; // above the panel, below the hover cards (2)
        if (back != nullptr) {
            glow_ = add<godot::TextureRect>(hud, "BattleAdvisorGlow", layer);
            frame_ = add<godot::TextureRect>(hud, "BattleAdvisorFrame", layer);
            back_ = add<godot::TextureRect>(hud, "BattleAdvisorBack", layer);
            for (auto* image : {glow_, frame_, back_}) image->set_expand_mode(godot::TextureRect::EXPAND_IGNORE_SIZE);
            godot::Ref<godot::CanvasItemMaterial> additive;
            additive.instantiate();
            additive->set_blend_mode(godot::CanvasItemMaterial::BLEND_MODE_ADD);
            glow_->set_material(additive);
            const auto backs = back->list(data::ui::Field::blank_texture_name);
            const auto frames = back->list(data::ui::Field::icon_alternate_texture_name);
            if (!backs.empty()) back_->set_texture(texture(backs.front()));
            if (!frames.empty()) frame_->set_texture(texture(frames[0]));
            if (frames.size() > 1) glow_->set_texture(texture(frames[1]));
            width_units_ = static_cast<float>(back->vec2(data::ui::Field::size).value_or(data::ui::Vec2{}).x);
            const auto offset = back->vec2(data::ui::Field::offset).value_or(data::ui::Vec2{});
            inset_units_ = godot::Vector2(static_cast<float>(offset.x), static_cast<float>(offset.y));
            connector_ = memnew(godot::Polygon2D);
            connector_->set_name("BattleAdvisorConnector");
            connector_->set_z_index(layer);
            hud.add_child(connector_);
            connector_->hide();
        }
        label_ = add<godot::Label>(hud, "BattleAdvisorText", layer);
        label_->set_autowrap_mode(godot::TextServer::AUTOWRAP_WORD_SMART);
        const auto* style = catalog.find("text_tactical_help");
        if (style == nullptr) style = catalog.find("text_galactic_help");
        godot::Color ink(192.0F / 255, 192.0F / 255, 192.0F / 255);
        if (style != nullptr) {
            face_ = fonts.resolve({std::string(style->text(data::ui::Field::font_name)),
                style->integer(data::ui::Field::font_point_size).value_or(0)}, std::string(language));
            label_->add_theme_font_override("font", fonts.font(face_, true)); // CARD-19: command-bar text is bold
            if (const auto tint = style->color(data::ui::Field::text_color))
                ink = godot::Color(tint->r / 255.0F, tint->g / 255.0F, tint->b / 255.0F);
            label_->add_theme_constant_override("outline_size", style->flag(data::ui::Field::text_outline) ? 1 : 0);
            label_->add_theme_color_override("font_outline_color", godot::Color(0, 0, 0, 1));
        }
        label_->add_theme_color_override("font_color", ink);
    }

    void urgent(std::string text) {
        if (!text.empty()) queue_.urgent(std::move(text));
    }

    // One frame: `open` is whether a popup may be built (WGUI-68), `covered` whether an encyclopedia hides it (WGUI-70).
    // Returns true when a new line's popup was accepted, for its advisor sound.
    [[nodiscard]] bool service(const double seconds, const double seconds_per_character, const bool open, const bool covered,
        const presentation::ui::ReferenceSpace& space, const presentation::ui::ShellPlacement& placement) {
        if (label_ == nullptr) return false;
        bool accepted = false;
        if (const auto line = queue_.advance(seconds, open)) {
            const auto text = godot::String::utf8(line->c_str());
            label_->set_text(text);
            queue_.hold(seconds_per_character * static_cast<double>(text.length()));
            accepted = true;
        }
        const bool shown = queue_.alpha() > 0 && !covered;
        const float alpha = static_cast<float>(queue_.alpha()) / 255.0F;
        // The advisor point of the tactical shell (CARD-19: (64,430) at 1280x720, where the hover encyclopedia anchors); the
        // popup's bottom-left is there and it grows upward.
        constexpr float anchor_y = static_cast<float>((720.0 - 430.0) * presentation::ui::reference_height / 720.0);
        const auto anchor = presentation::ui::shell_to_screen({64.0F, anchor_y, 0, 0}, placement);
        const float scale = static_cast<float>(placement.scale);
        const bool boxed = back_ != nullptr && width_units_ > 0.0F;
        const godot::Vector2 inset = boxed ? inset_units_ * scale : godot::Vector2();
        const float width = boxed ? width_units_ * scale
            : static_cast<float>(space.viewport.width) - static_cast<float>(anchor.x);
        label_->add_theme_font_size_override("font_size",
            std::max(1, presentation::ui::font_pixel_height(face_.point_size, presentation::ui::font_screen_height(space))));
        label_->set_size(godot::Vector2(std::max(1.0F, width - 2.0F * inset.x), 0));
        const float height = label_->get_combined_minimum_size().y;
        const godot::Rect2 panel(static_cast<float>(anchor.x), static_cast<float>(anchor.y) - height - 2.0F * inset.y,
            width, height + 2.0F * inset.y);
        label_->set_position(panel.position + inset);
        label_->set_modulate(godot::Color(1, 1, 1, alpha));
        label_->set_visible(shown);
        if (back_ != nullptr) {
            const std::array<std::pair<godot::TextureRect*, godot::Rect2>, 3> layers{{{glow_, panel.grow(popup_glow_units * scale)},
                {frame_, panel.grow(popup_edge_units * scale)}, {back_, panel}}};
            for (const auto& [image, box] : layers) {
                image->set_position(box.position);
                image->set_size(box.size);
                image->set_visible(shown && boxed && image->get_texture().is_valid());
                image->set_modulate(godot::Color(1, 1, 1, alpha));
            }
            glow_->set_modulate(popup_glow_tint(alpha));
            godot::PackedVector2Array points;
            godot::PackedColorArray colours;
            popup_connector(panel, scale, alpha, points, colours);
            connector_->set_polygon(points);
            connector_->set_vertex_colors(colours);
            connector_->set_visible(shown && boxed);
        }
        return accepted;
    }

private:
    template <class T>
    static T* add(godot::Control& hud, const char* name, const int layer) {
        auto* node = memnew(T);
        node->set_name(name);
        node->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        node->set_z_index(layer);
        hud.add_child(node);
        node->hide();
        return node;
    }

    presentation::ui::AdvisorQueue queue_;
    presentation::ui::ResolvedFont face_;
    godot::TextureRect* glow_{};
    godot::TextureRect* frame_{};
    godot::TextureRect* back_{};
    godot::Polygon2D* connector_{};
    godot::Label* label_{};
    float width_units_{};
    godot::Vector2 inset_units_{};
};

} // namespace eawr::presentation::godot_backend
