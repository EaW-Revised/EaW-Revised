#pragma once

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include <cstddef>
#include <string>

namespace eawr::viewer::galactic {
// Text-button faces prefer Blank, falling back to Icon when no Blank is authored.
[[nodiscard]] inline std::string command_bar_text_button_face(const data::ui::CommandBarComponent& style) {
    const auto blank = style.list(data::ui::Field::blank_texture_name);
    if (!blank.empty()) return blank.front();
    const auto icon = style.list(data::ui::Field::icon_texture_name);
    return icon.empty() ? std::string{} : icon.front();
}
// Command-bar artwork combines the authored component and viewport scales.
[[nodiscard]] inline float command_bar_component_scale(const data::ui::CommandBarComponent& style, float ui_scale) {
    return ui_scale * style.number(data::ui::Field::scale).value_or(1.0F);
}
// GHUD-S100: a focused ground slot's icon size. A landed company on a Pad_* component is drawn at its texture size times the
// viewport scale only: the pad's authored Scale (Remake 1.5) does not enlarge it, idle or hovered (retail capture, Remake
// stack, Fondor and Abregado-Rae, legacy #8489). A structure slot keeps its authored Scale (Remake 0.9 matched the capture).
[[nodiscard]] inline float ground_slot_icon_scale(const bool company_pad, const data::ui::CommandBarComponent* style,
    float ui_scale) {
    return company_pad || !style ? ui_scale : command_bar_component_scale(*style, ui_scale);
}
// #9397: the ship picture inside a galaxy-map fleet stack is the texture times the viewport scale times the component's
// `Size` X (the icon scale; 1 when absent or not positive). The stack ellipse keeps the authored `Scale`; the picture does not
// take it a second time (retail overview frames, Remake stack: the pictures are about twice the size of Scale x Size).
[[nodiscard]] inline float fleet_ship_image_scale(const data::ui::CommandBarComponent& style, float ui_scale) {
    const auto size = style.vec2(data::ui::Field::size).value_or(data::ui::Vec2{1.0F, 0.0F});
    return ui_scale * (size.x > 0 ? size.x : 1.0F);
}
// #9397: where a stack's picture (the ship, the landed company's picture, the stealth overlay) sits inside its button: the
// texture at fleet_ship_image_scale, centred in the button and lifted by `layer_offset` (the component's Offset X, reference
// pixels) once per stack layer. One rule for the fleet stack and the landed stack.
struct StackPicture final { float x{}, y{}, width{}, height{}; };
[[nodiscard]] inline StackPicture stack_picture(const data::ui::CommandBarComponent& style, float ui_scale, float button_width,
    float button_height, float texture_width, float texture_height, float layer_offset, std::size_t layer) {
    const float scale = fleet_ship_image_scale(style, ui_scale);
    const float width = texture_width * scale, height = texture_height * scale;
    return {(button_width - width) * 0.5F, (button_height - height) * 0.5F - layer_offset * static_cast<float>(layer) * ui_scale,
        width, height};
}
// A face drawn under one pixel on either side is not drawn: a mod hides a button by authoring a Scale of 0.001, and its
// caption, which is drawn from the same component, goes with it (legacy #8369).
[[nodiscard]] inline bool button_face_collapsed(const data::ui::ReferenceRect& face_pixels) {
    return face_pixels.width < 1.0F || face_pixels.height < 1.0F;
}
// A bone-only text button uses its authored face dimensions around the bone origin.
[[nodiscard]] inline data::ui::ShellAnchor bone_button_anchor(const data::ui::ShellBone& bone,
    float width, float height, float scale) {
    data::ui::ShellAnchor anchor;
    anchor.name = bone.name;
    anchor.origin = bone.origin;
    width *= scale;
    height *= scale;
    anchor.rect = {bone.origin.x - width * 0.5F, bone.origin.y - height * 0.5F, width, height};
    return anchor;
}
// State artwork is sized in reference units, before shell_to_screen applies the viewport scale.
// It is centred on the component's bone, as in the shared button-quad rule.
[[nodiscard]] inline data::ui::ReferenceRect button_face_rect(const data::ui::ShellAnchor& anchor,
    float width, float height, float scale) {
    const auto origin = anchor.origin.value_or(eawr::assets::Vec2f{
        anchor.rect.x + anchor.rect.width * 0.5F, anchor.rect.y + anchor.rect.height * 0.5F});
    return bone_button_anchor({anchor.name, origin}, width, height, scale).rect;
}

}
