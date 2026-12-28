#include "eawr/core/json_text.hpp"
#include "battle_overlay.hpp"

#include "eawr/presentation/ui/battle_messages.hpp"

#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/range.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/style_box_texture.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <sstream>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;

// Main thread only: the overlays alive in the scene tree, for shown_top_bar().
std::vector<const EawrBattleOverlay*> overlays;

[[nodiscard]] std::string rect_json(const Rect2& rect) {
    std::ostringstream output;
    output << "[" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]";
    return output.str();
}

[[nodiscard]] std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

[[nodiscard]] std::string json(const std::string& value) {
    return eawr::core::json_quote_verbatim_controls(value);
}

// TP-07: diagnostic fallback, also used by the project Begin barrier.
constexpr float banner_top = 0.08F;
// BEP-03: the end panel's box, in screen fractions, below the win/lose message (BE-03 at 0.4).
constexpr float panel_width = 0.36F;
constexpr float panel_top = 0.5F;
constexpr float panel_height = 0.2F;

} // namespace

EawrOverlayButton::EawrOverlayButton() {
    set_mouse_filter(MOUSE_FILTER_STOP);
    set_focus_mode(FOCUS_NONE);
}

void EawrOverlayButton::set_caption(const KitTextStyle& style, const String& text, const float scale) {
    text_.draw(*this, style, text, Rect2(Vector2(), get_size()), HORIZONTAL_ALIGNMENT_CENTER, true, false, scale, 1.0F);
}

void EawrOverlayButton::activate() {
    ++presses_;
    godot::UtilityFunctions::print("EAWR battle overlay: ", get_name(), " pressed");
    if (action_) action_();
}

void EawrOverlayButton::set_rollover(const Ref<Texture2D>& texture, const bool swap_texture) {
    rollover_ = memnew(TextureRect);
    rollover_->set_texture(texture);
    if (!swap_texture) {
        const Ref<Image> image = texture->get_image();
        if (image.is_valid()) {
            image->convert(Image::FORMAT_RGB8);
            rollover_->set_texture(ImageTexture::create_from_image(image));
            Ref<CanvasItemMaterial> additive;
            additive.instantiate();
            additive->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
            rollover_->set_material(additive);
        }
    }
    rollover_->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    rollover_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
    rollover_->set_mouse_filter(MOUSE_FILTER_IGNORE);
    rollover_->set_draw_behind_parent(true);
    rollover_->hide();
    add_child(rollover_);
    connect("mouse_entered", Callable(rollover_, "show"));
    connect("mouse_exited", Callable(rollover_, "hide"));
}

void EawrOverlayButton::_gui_input(const Ref<InputEvent>& event) {
    const Ref<InputEventMouseButton> button = event;
    if (button.is_null() || button->get_button_index() != MOUSE_BUTTON_LEFT) return;
    if (button->is_pressed()) {
        armed_ = true;
    } else if (armed_) {
        armed_ = false;
        if (Rect2(Vector2(), get_size()).has_point(button->get_position())) {
            activate();
        }
    }
    accept_event();
}

EawrBattleOverlay::EawrBattleOverlay() {
    set_mouse_filter(MOUSE_FILTER_IGNORE);
    set_focus_mode(FOCUS_NONE);
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
    overlays.push_back(this);
}

std::optional<Rect2> EawrBattleOverlay::shown_top_bar() {
    std::optional<Rect2> bar;
    for (const EawrBattleOverlay* overlay : overlays) {
        // resume_ is shown exactly while a bar is.
        if (overlay->resume_ == nullptr || !overlay->resume_->is_visible_in_tree()) continue;
        Rect2 covered = overlay->banner_rect_.merge(Rect2(overlay->resume_->get_position(), overlay->resume_->get_size()));
        if (overlay->shell_rect_.has_area()) covered = covered.merge(overlay->shell_rect_);
        covered.position += overlay->get_global_position();
        bar = bar ? bar->merge(covered) : covered;
    }
    return bar;
}

EawrBattleOverlay::~EawrBattleOverlay() {
    std::erase(overlays, this);
    if (auto* rendering = RenderingServer::get_singleton())
        for (const auto& item : pause_items_) rendering->free_rid(item);
}

void EawrBattleOverlay::setup(Style style, std::function<void()> resume, std::function<void()> quit) {
    begin_action_ = resume;
    style_ = std::move(style);
    auto* rendering = RenderingServer::get_singleton();
    for (const auto& mesh : style_.pause_meshes) {
        const auto item = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(item, get_canvas_item());
        // HCB-09a: the pause shell in its mesh order, below the texts (0) and the child nodes.
        rendering->canvas_item_set_draw_index(item,
            static_cast<int>(pause_items_.size()) - static_cast<int>(style_.pause_meshes.size()));
        rendering->canvas_item_set_default_texture_repeat(item, RenderingServer::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
        rendering->canvas_item_set_default_texture_filter(item, RenderingServer::CANVAS_ITEM_TEXTURE_FILTER_LINEAR);
        if (mesh.blend == model::ShellBlend::additive) {
            if (pause_additive_.is_null()) {
                pause_additive_.instantiate();
                pause_additive_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
            }
            rendering->canvas_item_set_material(item, pause_additive_->get_rid());
        }
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) set_process(true);
        pause_items_.push_back(item);
    }
    // After the end the whole view stops the pointer, so the finished battle takes no orders.
    panel_ = memnew(Control);
    panel_->set_name("EawrBattleEndPanel");
    panel_->set_mouse_filter(MOUSE_FILTER_STOP);
    panel_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
    panel_->set_visible(false);
    add_child(panel_);
    result_status_ = memnew(EawrUiLabel);
    result_status_->set_role("L_Text");
    result_status_->add_theme_color_override("L_Text_top", Color(1, 1, 1, 1));
    result_status_->add_theme_color_override("L_Text_bottom", Color(1, 1, 1, 1));
    result_status_->set_wrap(true);
    result_status_->set_clip_contents(true);
    result_status_->set_mouse_filter(MOUSE_FILTER_IGNORE);
    panel_->add_child(result_status_);
    resume_ = memnew(EawrOverlayButton);
    resume_->set_name("EawrResumeGame");
    resume_->set_action(std::move(resume));
    resume_->set_visible(false);
    add_child(resume_);
    if (style_.pause_rollover.is_valid()) resume_->set_rollover(style_.pause_rollover, style_.pause_rollover_swap);
    quit_ = memnew(EawrOverlayButton);
    quit_->set_name("EawrQuitGame");
    quit_->set_action(std::move(quit));
    quit_->set_visible(false);
    add_child(quit_);
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrBattleOverlay::show_message(const std::optional<bool> won) {
    if (message_ == won) return;
    message_ = won;
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrBattleOverlay::show_countdown(const String& text, const Color& colour, const double x_share, const double y_share) {
    if (countdown_ == text && countdown_colour_ == colour && countdown_x_ == x_share && countdown_y_ == y_share) return;
    countdown_ = text; countdown_colour_ = colour; countdown_x_ = x_share; countdown_y_ = y_share;
    layout_countdown();
}

void EawrBattleOverlay::show_countdown_lines(std::vector<CountdownLine> lines, const double x_share, const double y_share,
                                             const double spacing_share) {
    if (lines_ == lines && lines_x_ == x_share && lines_y_ == y_share && lines_spacing_ == spacing_share) return;
    lines_ = std::move(lines); lines_x_ = x_share; lines_y_ = y_share; lines_spacing_ = spacing_share;
    layout_countdown_lines();
}

void EawrBattleOverlay::layout_countdown_lines() {
    const Vector2 size = get_size();
    while (lines_text_.size() < lines_.size()) lines_text_.emplace_back();
    for (std::size_t index = 0; index < lines_text_.size(); ++index) {
        if (index >= lines_.size() || size.x <= 0.0F || size.y <= 0.0F) {
            lines_text_[index].draw(*this, KitTextStyle{}, String(), Rect2(), HORIZONTAL_ALIGNMENT_LEFT, false, false, 1.0F, 1.0F);
            continue;
        }
        int pixels = 0;
        const KitTextStyle style = text_style(style_.countdown, lines_[index].colour, pixels);
        const float width = text_width(style_.countdown, pixels, lines_[index].text);
        const float height = style.font.is_valid() ? style.font->get_height(style.size) : 0.0F;
        const Rect2 rect(static_cast<float>(lines_x_) * size.x,
            static_cast<float>(lines_y_ + lines_spacing_ * static_cast<double>(index)) * size.y, width, height);
        lines_text_[index].draw(*this, style, lines_[index].text, rect, HORIZONTAL_ALIGNMENT_LEFT, false, false, size.y / 720.0F, 1.0F);
    }
}

void EawrBattleOverlay::layout_countdown() {
    const Vector2 size = get_size();
    countdown_rect_ = Rect2();
    if (countdown_.is_empty() || size.x <= 0.0F || size.y <= 0.0F) {
        countdown_text_.draw(*this, KitTextStyle{}, String(), Rect2(), HORIZONTAL_ALIGNMENT_LEFT, false, false, 1.0F, 1.0F);
        return;
    }
    const KitTextStyle style = text_style(style_.countdown, countdown_colour_, countdown_pixels_);
    const float width = text_width(style_.countdown, countdown_pixels_, countdown_);
    const float height = style.font.is_valid() ? style.font->get_height(style.size) : 0.0F;
    countdown_rect_ = Rect2(static_cast<float>(countdown_x_) * size.x, static_cast<float>(countdown_y_) * size.y, width, height);
    countdown_text_.draw(*this, style, countdown_, countdown_rect_, HORIZONTAL_ALIGNMENT_LEFT, false, false, size.y / 720.0F, 1.0F);
}

void EawrBattleOverlay::set_pause_notice(const String& text) {
    if (pause_notice_ == text) return;
    pause_notice_ = text; set_meta("notice", text); laid_out_ = godot::Vector2(-1.0F, -1.0F); relayout(); queue_redraw();
}

void EawrBattleOverlay::set_project_ink(const bool project) {
    if (project_ink_ == project) return;
    project_ink_ = project; laid_out_ = godot::Vector2(-1.0F, -1.0F); relayout();
}

void EawrBattleOverlay::set_resume_caption(const String& text, const String& tooltip) {
    if (resume_caption_ == text) return;
    resume_caption_ = text;
    if (resume_) { resume_->set_meta("caption", text); resume_->set_tooltip_text(tooltip); }
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout(); queue_redraw();
}

void EawrBattleOverlay::set_resume_enabled(const bool enabled) {
    resume_enabled_ = enabled;
    if (resume_ == nullptr) return;
    resume_->set_mouse_filter(enabled ? MOUSE_FILTER_STOP : MOUSE_FILTER_IGNORE);
    resume_->set_modulate(enabled ? Color(1, 1, 1, 1) : Color(0.5F, 0.5F, 0.5F, 1.0F));
}

void EawrBattleOverlay::show_paused(const bool paused) {
    if (paused_ == paused) return;
    paused_ = paused;
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrBattleOverlay::show_end(const std::optional<bool> won) {
    if (ended_ == won) return;
    ended_ = won;
    set_process_input(ready_ || ended_.has_value());
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrBattleOverlay::set_results(const model::BattleResults& results) {
    if (results_ == results) return;
    results_ = results;
    if (ended_) {
        if (result_dialog_) layout_results();
        else {
            laid_out_ = Vector2(-1.0F, -1.0F);
            relayout();
        }
    }
}

void EawrBattleOverlay::allow_save_replay(const bool allowed) {
    save_replay_allowed_ = allowed;
    if (result_dialog_) for (auto& gadget : result_dialog_->gadgets) {
        if (gadget.id == "IDC_SAVE_REPLAY_BUTTON" && gadget.control)
            gadget.control->set_visible(allowed && static_cast<bool>(style_.save_replay));
    }
}

void EawrBattleOverlay::save_replay() {
    if (!ended_ || !save_replay_allowed_ || !style_.save_replay
        || (save_screen_ && UtilityFunctions::is_instance_id_valid(save_screen_id_))) return;
    save_screen_ = style_.save_replay();
    if (save_screen_) save_screen_id_ = static_cast<int64_t>(save_screen_->get_instance_id());
}

void EawrBattleOverlay::scroll_your(const double value) {
    result_scroll_[0] = static_cast<std::size_t>(std::max(0.0, value));
    layout_results();
}

void EawrBattleOverlay::scroll_enemy(const double value) {
    result_scroll_[1] = static_cast<std::size_t>(std::max(0.0, value));
    layout_results();
}

void EawrBattleOverlay::layout_results() {
    if (!result_dialog_ || !ended_) return;
    // The LAN notice uses free header space, never a popup over either loss pane.
    model::PixelRect header{};
    double losses_top = get_size().y;
    for (const auto& gadget : result_dialog_->gadgets) {
        if (gadget.id == "IDC_TITLE_STATIC") {
            header.x = gadget.rect.x;
            header.width = gadget.rect.width;
        }
        if (gadget.id == "IDC_TITLE_STATIC" || gadget.id == "IDC_TIME_STATIC"
            || gadget.id == "IDC_BATTLE_END_PLANET_STATIC")
            header.height = std::max(header.height, gadget.rect.y + gadget.rect.height);
        if (gadget.id == "IDC_STATIC_LOSS1" || gadget.id == "IDC_STATIC_LOSS2"
            || gadget.id.starts_with("IDC_YOUR_UNIT") || gadget.id.starts_with("IDC_ENEMY_UNIT")
            || gadget.id.starts_with("IDC_YOUR_HERO") || gadget.id.starts_with("IDC_ENEMY_HERO"))
            losses_top = std::min(losses_top, gadget.rect.y);
    }
    const auto status = model::battle_result_status_rect(header, losses_top);
    result_status_->set_theme(result_dialog_->frame->get_theme());
    result_losses_top_ = losses_top;
    result_status_->set_position(Vector2(static_cast<float>(status.x), static_cast<float>(status.y)));
    result_status_->set_size(Vector2(static_cast<float>(status.width), static_cast<float>(status.height)));
    result_status_->set_text(String::utf8(results_.status_message.c_str()));
    result_status_->set_visible(!results_.status_message.empty() && status.width > 0 && status.height > 0);
    result_status_->move_to_front();
    for (std::size_t side = 0; side < result_scroll_.size(); ++side) {
        result_scroll_[side] = std::min(result_scroll_[side], model::loss_scroll_max(results_.losses[side].size()));
    }
    for (auto& gadget : result_dialog_->gadgets) {
        if (gadget.id == "IDC_BATTLE_VICTORY_IMAGE") {
            if (auto* image = Object::cast_to<TextureRect>(gadget.control)) {
                const auto texture = !results_.picture.empty() && style_.result_picture
                    ? style_.result_picture(results_.picture) : Ref<Texture2D>();
                image->set_texture(texture);
                image->set_visible(texture.is_valid());
            }
        }
        if (auto* label = Object::cast_to<EawrUiLabel>(gadget.control)) {
            if (gadget.id == "IDC_TITLE_STATIC") label->set_text(*ended_ ? style_.victory_title : style_.defeat_title);
            else if (gadget.id == "IDC_TIME_STATIC") label->set_text(style_.battle_time + " "
                + String(model::battle_time_text(results_.elapsed_milliseconds).c_str()));
        }
        for (std::size_t side = 0; side < 2; ++side) {
            const std::string prefix = side == 0 ? "IDC_YOUR_" : "IDC_ENEMY_";
            if (gadget.id == prefix + "LOSS_VAL_STATIC") {
                if (auto* label = Object::cast_to<EawrUiLabel>(gadget.control))
                    label->set_text(String(results_.scores[side].c_str()));
            }
            for (std::size_t slot = 0; slot < model::battle_loss_visible_entries; ++slot) {
                const auto index = result_scroll_[side] + slot;
                const auto* row = index < results_.losses[side].size() ? &results_.losses[side][index] : nullptr;
                if (gadget.id == prefix + "UNIT_NAME" + std::to_string(slot)) {
                    if (auto* label = Object::cast_to<EawrUiLabel>(gadget.control)) {
                        const String name = row != nullptr && style_.result_name ? style_.result_name(row->name) : String();
                        const String count = row != nullptr && row->count > 1
                            ? " x " + String(std::to_string(row->count).c_str()) : String();
                        label->set_text(row != nullptr ? name + count : String());
                    }
                }
                if (gadget.id == prefix + "UNIT" + std::to_string(slot)) {
                    if (auto* icon = Object::cast_to<TextureRect>(gadget.control)) {
                        icon->set_texture(row != nullptr && style_.result_icon ? style_.result_icon(row->name) : Ref<Texture2D>());
                        icon->set_visible(row != nullptr);
                    }
                }
            }
            if (gadget.id == prefix + "SCROLLBAR") {
                if (auto* range = Object::cast_to<Range>(gadget.control)) {
                    range->set_max(static_cast<double>(model::loss_scroll_max(results_.losses[side].size())));
                    range->set_value_no_signal(static_cast<double>(result_scroll_[side]));
                    range->set_visible(model::loss_scroll_max(results_.losses[side].size()) != 0);
                }
            }
            for (std::size_t slot = 0; slot < 5; ++slot) {
                if (gadget.id != prefix + "HERO" + std::to_string(slot)) continue;
                if (auto* icon = Object::cast_to<TextureRect>(gadget.control)) {
                    const auto& heroes = results_.heroes[side];
                    const auto* hero = slot < heroes.size() ? &heroes[slot] : nullptr;
                    icon->set_texture(hero && style_.result_icon ? style_.result_icon(hero->name) : Ref<Texture2D>());
                    icon->set_visible(hero != nullptr);
                }
            }
        }
    }
}

void EawrBattleOverlay::show_begin(const bool ready) {
    if (ready_ == ready) return;
    ready_ = ready;
    set_mouse_filter(ready ? MOUSE_FILTER_STOP : MOUSE_FILTER_IGNORE);
    set_process_input(ready || ended_.has_value());
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrBattleOverlay::_input(const Ref<InputEvent>& event) {
    if (save_screen_ && UtilityFunctions::is_instance_id_valid(save_screen_id_)) return;
    // WBF-10: the local Begin barrier also admits keyboard activation. These
    // bindings are the viewer's input policy, not a claim about retail key routing.
    if (!ready_ && !ended_) return;
    const auto* key = Object::cast_to<InputEventKey>(event.ptr());
    if (key == nullptr || !key->is_pressed() || key->is_echo()) return;
    if (ended_) {
        // MNU-45: the finished battle's dialog continues on Enter, Space and Escape as well as its
        // Continue button (the same action; the host leaves the battle on the next frame).
        const auto code = key->get_keycode();
        if (result_dialog_ && (code == KEY_ENTER || code == KEY_KP_ENTER || code == KEY_SPACE || code == KEY_ESCAPE)) {
            quit_->activate();
            get_viewport()->set_input_as_handled();
        }
        return;
    }
    if (key->get_keycode() == KEY_ENTER || key->get_keycode() == KEY_KP_ENTER || key->get_keycode() == KEY_SPACE) {
        // The same action as the Begin button, without manufacturing a mouse event.
        if (begin_action_) begin_action_();
        get_viewport()->set_input_as_handled();
    }
}

void EawrBattleOverlay::_notification(const int what) {
    if (what == NOTIFICATION_RESIZED || what == NOTIFICATION_READY || what == NOTIFICATION_ENTER_TREE) relayout();
    // Processed only with a scrolling pause mesh (setup); it moves while the game is paused (HCB-M4).
    if (what == NOTIFICATION_PROCESS) {
        pause_effect_time_ = model::advance_shell_effect_time(pause_effect_time_, get_process_delta_time());
        if (pause_shell_at_) draw_pause_shell();
    }
    if (what == NOTIFICATION_DRAW && ended_ && !result_dialog_ && panel_rect_.size.x > 0.0F) {
        // BEP-03: a dark box with a hairline in the result's colour.
        const Color edge = *ended_ ? style_.win : style_.lose;
        draw_rect(panel_rect_, Color(0.0F, 0.0F, 0.0F, 0.75F), true);
        draw_rect(panel_rect_, Color(edge.r, edge.g, edge.b, 0.8F), false, 1.0F);
    }
}

KitTextStyle EawrBattleOverlay::text_style(const Font& font, const Color& colour, int& pixels) const {
    KitTextStyle style;
    style.font = font.font;
    const model::ReferenceSpace space = style_.space ? style_.space() : model::ReferenceSpace{};
    pixels = model::font_pixels({font.point_size, false, 1.0}, model::font_screen_height(space)).glyph_height;
    style.size = pixels;
    style.top = style.bottom = colour;
    style.smear = font.smear;
    return style;
}

float EawrBattleOverlay::text_width(const Font& font, const int pixels, const String& text) const {
    if (font.font.is_null() || pixels <= 0) return 0.0F;
    return font.font->get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x;
}

void EawrBattleOverlay::draw_pause_shell() {
    auto* rendering = RenderingServer::get_singleton();
    shell_rect_ = Rect2();
    bool shell_started = false;
    for (std::size_t index = 0; index < pause_items_.size(); ++index) {
        const auto item = pause_items_[index];
        rendering->canvas_item_set_visible(item, pause_shell_at_.has_value());
        rendering->canvas_item_clear(item);
        const auto& mesh = style_.pause_meshes[index];
        if (!pause_shell_at_ || mesh.texture.is_null()) continue;
        PackedVector2Array points, uvs;
        PackedColorArray colours;
        PackedInt32Array indices;
        for (const auto& triangle : mesh.triangles) for (const auto& vertex : triangle.vertices) {
            const auto point = model::shell_point_to_screen(vertex.position.x, vertex.position.y, *pause_shell_at_);
            indices.push_back(static_cast<int32_t>(points.size()));
            points.push_back(Vector2(static_cast<float>(point.x), static_cast<float>(point.y)));
            const Vector2 at = points[points.size() - 1];
            shell_rect_ = shell_started ? shell_rect_.expand(at) : Rect2(at, Vector2());
            shell_started = true;
            const auto uv = model::scrolled_shell_uv(vertex.uv, mesh.uv_scroll_rate, pause_effect_time_);
            uvs.push_back(Vector2(uv.x, uv.y));
            colours.push_back(Color(1, 1, 1, 1));
        }
        rendering->canvas_item_add_triangle_array(item, indices, points, colours, uvs, PackedInt32Array(),
            PackedFloat32Array(), mesh.texture->get_rid());
    }
}

void EawrBattleOverlay::relayout() {
    const Vector2 size = get_size();
    if (size.x <= 0.0F || size.y <= 0.0F || size == laid_out_ || resume_ == nullptr) return;
    laid_out_ = size;
    layout_countdown();
    layout_countdown_lines();
    if (result_dialog_ && result_dialog_->frame != nullptr && result_built_size_ != size) {
        result_dialog_->frame->queue_free();
        result_dialog_.reset();
    }
    const float scale = size.y / 720.0F;
    // BE-03: centred, its top at 0.4 of the height.
    message_rect_ = Rect2();
    if (message_ && !ended_) {
        const Color colour = *message_ ? style_.win : style_.lose;
        const KitTextStyle style = text_style(style_.message, colour, message_pixels_);
        const String& text = *message_ ? style_.win_text : style_.lose_text;
        const float width = text_width(style_.message, message_pixels_, text);
        const model::MessagePlacement at = model::battle_message_placement(size.x, size.y, width);
        const float height = style.font.is_valid() ? style.font->get_height(style.size) : 0.0F;
        message_rect_ = Rect2(static_cast<float>(at.x), static_cast<float>(at.y), width, height);
        message_text_.draw(*this, style, text, message_rect_, HORIZONTAL_ALIGNMENT_LEFT, false, false, scale, 1.0F);
    } else {
        message_text_.draw(*this, KitTextStyle{}, String(), Rect2(), HORIZONTAL_ALIGNMENT_LEFT, false, false, 1.0F, 1.0F);
    }
    // TM-09, TP-07: the pause text, and Resume Game under it.
    int banner_pixels = 0;
    int button_pixels = 0;
    const KitTextStyle button_style = text_style(style_.button, style_.button_colour, button_pixels);
    const float button_line = button_style.font.is_valid() ? button_style.font->get_height(button_style.size) : 0.0F;
    banner_rect_ = Rect2();
    const bool banner = (paused_ || ready_) && !ended_;
    const bool native_pause = paused_ && !ready_ && !ended_ && style_.pause_text && style_.pause_button;
    const model::ReferenceSpace reference = style_.space ? style_.space() : model::ReferenceSpace{};
    const model::ShellPlacement pause_at{static_cast<double>(size.x) / 2.0, 0.0, reference.scale};
    pause_shell_at_ = native_pause ? std::optional(pause_at) : std::nullopt;
    draw_pause_shell();
    const String& banner_caption = ready_ ? style_.loading_title : (pause_notice_.is_empty() ? style_.paused_text : pause_notice_);
    const String& button_caption = ready_ ? style_.begin_text : resume_caption_.is_empty() ? style_.resume_text : resume_caption_;
    if (banner) {
        // #10375: the project's own bars are near white with an outline; the authored red is hard to read on a gold shell.
        const Color project(0.96F, 0.96F, 0.96F, 1.0F);
        Font banner_font = style_.banner;
        KitTextStyle style = text_style(banner_font, project_ink_ ? project : style_.paused, banner_pixels);
        float width = text_width(banner_font, banner_pixels, banner_caption);
        // GHUD-S66: a caption wider than the shell's text area shrinks a point at a time, down to 6 points; it is never cut.
        const float room = native_pause ? static_cast<float>(style_.pause_text->width * reference.scale) : 0.0F;
        while (room > 0.0F && width > room && banner_font.point_size > 6) {
            --banner_font.point_size;
            style = text_style(banner_font, style.top, banner_pixels);
            width = text_width(banner_font, banner_pixels, banner_caption);
        }
        style.outline = project_ink_;
        const float height = style.font.is_valid() ? style.font->get_height(style.size) : 0.0F;
        banner_rect_ = Rect2((size.x - width) * 0.5F, size.y * banner_top, width, height);
        if (native_pause) {
            const auto rect = model::shell_to_screen(*style_.pause_text, pause_at);
            banner_rect_ = Rect2(static_cast<float>(rect.x), static_cast<float>(rect.y),
                static_cast<float>(rect.width), static_cast<float>(rect.height));
            if (rect.height == 0.0) {
                banner_rect_.position.y -= height / 2.0F;
                banner_rect_.size.y = height;
            }
        }
        if (width > banner_rect_.size.x) banner_rect_ = Rect2(banner_rect_.get_center().x - (width + 2.0F) * 0.5F,
            banner_rect_.position.y, width + 2.0F, banner_rect_.size.y);
        banner_text_.draw(*this, style, banner_caption, banner_rect_,
            native_pause ? HORIZONTAL_ALIGNMENT_CENTER : HORIZONTAL_ALIGNMENT_LEFT, native_pause, false, scale, 1.0F);
        const float button_width = text_width(style_.button, button_pixels, button_caption) + 16.0F * scale;
        resume_->set_position(Vector2((size.x - button_width) * 0.5F, banner_rect_.get_end().y + 4.0F * scale));
        resume_->set_size(Vector2(button_width, button_line + 6.0F * scale));
        KitTextStyle resume_style = button_style;
        if (native_pause) {
            const auto rect = model::shell_to_screen(*style_.pause_button, pause_at);
            resume_->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
            resume_->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
            int native_pixels = 0;
            resume_style = text_style(style_.native_button, style_.button_colour, native_pixels);
            resume_style.emboss = style_.button_emboss;
            resume_style.outline = style_.button_outline;
        }
        float caption_scale = scale;
        if (project_ink_ && style_.project_button) {
            resume_style = style_.project_button(size.y, reference.scale);
            caption_scale = static_cast<float>(reference.scale);
        }
        resume_->set_caption(resume_style, button_caption, caption_scale);
    } else {
        banner_text_.draw(*this, KitTextStyle{}, String(), Rect2(), HORIZONTAL_ALIGNMENT_LEFT, false, false, 1.0F, 1.0F);
    }
    resume_->set_visible(banner);
    set_resume_enabled(resume_enabled_);
    // BEP-03: the end panel.
    panel_rect_ = Rect2();
    if (ended_) {
        if (!result_dialog_ && style_.results_dialog) {
            result_dialog_.emplace(style_.results_dialog(size));
            result_built_size_ = size;
            if (result_dialog_->frame == nullptr) result_dialog_.reset();
            else {
                panel_->add_child(result_dialog_->frame);
                for (auto& gadget : result_dialog_->gadgets) {
                    if (gadget.class_name == "PETROGLYPH_DIALOG_IMAGE") {
                        if (gadget.control != nullptr) gadget.control->queue_free();
                        auto* icon = memnew(TextureRect);
                        icon->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
                        icon->set_mouse_filter(MOUSE_FILTER_IGNORE);
                        icon->set_position(Vector2(static_cast<float>(gadget.rect.x), static_cast<float>(gadget.rect.y))
                            - result_dialog_->frame->get_position());
                        icon->set_size(Vector2(static_cast<float>(gadget.rect.width), static_cast<float>(gadget.rect.height)));
                        result_dialog_->frame->add_child(icon);
                        gadget.control = icon;
                        // WBF-45b: the line under each losses heading.
                        if (gadget.id == "IDC_RIGHT_ARROW1" || gadget.id == "IDC_RIGHT_ARROW2") {
                            if (style_.result_picture) icon->set_texture(style_.result_picture("i_tree_arrow_right.tga"));
                        } else {
                            icon->hide();
                        }
                    } else if (gadget.id == "IDC_CONTINUE_BUTTON" && gadget.control != nullptr) {
                        if (auto* skin = Object::cast_to<EawrUiButton>(gadget.control)) {
                            skin->set_text(style_.exit_text);
                            skin->connect("pressed", callable_mp(quit_, &EawrOverlayButton::activate));
                        }
                        quit_->set_position(gadget.control->get_position() + result_dialog_->frame->get_position());
                        quit_->set_size(gadget.control->get_size());
                        quit_->set_caption(button_style, String(), scale);
                    } else if (gadget.id == "IDC_SAVE_REPLAY_BUTTON" && gadget.control != nullptr) {
                        gadget.control->set_visible(save_replay_allowed_ && static_cast<bool>(style_.save_replay));
                        gadget.control->connect("pressed", callable_mp(this, &EawrBattleOverlay::save_replay));
                    } else if (gadget.id == "IDC_YOUR_SCROLLBAR" || gadget.id == "IDC_ENEMY_SCROLLBAR") {
                        // The stock resource marks these trackbars vertical. Keep their
                        // authored rect/variation and use the existing vertical scroll skin.
                        if (gadget.control != nullptr) gadget.control->queue_free();
                        auto* bar = memnew(VScrollBar);
                        bar->set_theme_type_variation(String(gadget.variation.c_str()));
                        bar->set_position(Vector2(static_cast<float>(gadget.rect.x), static_cast<float>(gadget.rect.y))
                            - result_dialog_->frame->get_position());
                        bar->set_size(Vector2(static_cast<float>(gadget.rect.width), static_cast<float>(gadget.rect.height)));
                        result_dialog_->frame->add_child(bar);
                        for (const auto& [name, slot] : {std::pair{"decrement", "Scroll_Up_Button"},
                            std::pair{"decrement_highlight", "Scroll_Up_Button_Mouse_Over"},
                            std::pair{"decrement_pressed", "Scroll_Up_Button_Pressed"},
                            std::pair{"increment", "Scroll_Down_Button"},
                            std::pair{"increment_highlight", "Scroll_Down_Button_Mouse_Over"},
                            std::pair{"increment_pressed", "Scroll_Down_Button_Pressed"}}) {
                            bar->add_theme_icon_override(name, bar->get_theme_icon(slot, String(gadget.variation.c_str())));
                        }
                        for (const auto& [name, slot] : {std::pair{"scroll", "Scroll_Middle"},
                            std::pair{"scroll_focus", "Scroll_Middle"}, std::pair{"grabber", "Scroll_Tab"},
                            std::pair{"grabber_highlight", "Scroll_Tab"}, std::pair{"grabber_pressed", "Scroll_Tab"}}) {
                            Ref<StyleBoxTexture> skin;
                            skin.instantiate();
                            const auto texture = bar->get_theme_icon(slot, String(gadget.variation.c_str()));
                            skin->set_texture(texture);
                            if (texture.is_valid()) {
                                skin->set_content_margin(SIDE_TOP, static_cast<float>(texture->get_height()) / 2.0F);
                                skin->set_content_margin(SIDE_BOTTOM, static_cast<float>(texture->get_height()) / 2.0F);
                            }
                            bar->add_theme_stylebox_override(name, skin);
                        }
                        gadget.control = bar;
                        if (auto* range = Object::cast_to<Range>(gadget.control)) {
                            range->set_step(1.0);
                            range->connect("value_changed", gadget.id == "IDC_YOUR_SCROLLBAR"
                                ? callable_mp(this, &EawrBattleOverlay::scroll_your) : callable_mp(this, &EawrBattleOverlay::scroll_enemy));
                        }
                    } else if (gadget.control != nullptr && gadget.id != "IDC_TITLE_STATIC"
                        && gadget.id != "IDC_TIME_STATIC" && gadget.id != "IDC_STATIC_LOSS1" && gadget.id != "IDC_STATIC_LOSS2"
                        && gadget.id != "IDC_YOUR_LOSS_VAL_STATIC" && gadget.id != "IDC_ENEMY_LOSS_VAL_STATIC"
                        && !gadget.id.starts_with("IDC_YOUR_UNIT_NAME") && !gadget.id.starts_with("IDC_ENEMY_UNIT_NAME")) {
                        gadget.control->hide(); // replay/network/land controls require their own contexts (WBF-47)
                    }
                }
            }
        }
        if (result_dialog_) {
            panel_rect_ = Rect2(Vector2(), size);
            layout_results();
        } else {
        panel_rect_ = Rect2(size.x * (1.0F - panel_width) * 0.5F, size.y * panel_top, size.x * panel_width,
                            size.y * panel_height);
        result_status_->set_position(panel_rect_.position + Vector2(0, panel_rect_.size.y * 0.55F));
        result_status_->set_size(Vector2(panel_rect_.size.x, panel_rect_.size.y * 0.15F));
        result_status_->add_theme_font_override("L_Text", button_style.font);
        result_status_->add_theme_font_size_override("L_Text", button_style.size);
        result_status_->set_text(String::utf8(results_.status_message.c_str()));
        result_status_->set_visible(!results_.status_message.empty());
        int title_pixels = 0;
        const KitTextStyle title_style = text_style(style_.message, *ended_ ? style_.win : style_.lose, title_pixels);
        const String& title = *ended_ ? style_.victory_title : style_.defeat_title;
        title_text_.draw(*this, title_style, title,
                         Rect2(panel_rect_.position, Vector2(panel_rect_.size.x, panel_rect_.size.y * 0.55F)),
                         HORIZONTAL_ALIGNMENT_CENTER, true, false, scale, 1.0F);
        const float button_width = text_width(style_.button, button_pixels, style_.quit_text) + 24.0F * scale;
        const float button_height = button_line + 8.0F * scale;
        quit_->set_position(Vector2(panel_rect_.get_center().x - button_width * 0.5F,
                                    panel_rect_.get_end().y - button_height - panel_rect_.size.y * 0.15F));
        quit_->set_size(Vector2(button_width, button_height));
        quit_->set_caption(button_style, style_.quit_text, scale);
        }
    } else {
        title_text_.draw(*this, KitTextStyle{}, String(), Rect2(), HORIZONTAL_ALIGNMENT_LEFT, false, false, 1.0F, 1.0F);
    }
    panel_->set_visible(ended_.has_value());
    quit_->set_mouse_filter(ended_ && result_dialog_ ? MOUSE_FILTER_IGNORE : MOUSE_FILTER_STOP);
    quit_->set_visible(ended_.has_value());
    queue_redraw();
}

std::optional<Rect2> EawrBattleOverlay::control_rect(const std::string_view name) const {
    if (name == "save_replay" && ended_ && result_dialog_) {
        for (const auto& gadget : result_dialog_->gadgets) {
            if (gadget.id == "IDC_SAVE_REPLAY_BUTTON" && gadget.control && gadget.control->is_visible())
                return gadget.control->get_global_rect();
        }
    }
    if (name == "countdown" && !countdown_.is_empty()) return countdown_rect_;
    if (name == "message" && message_ && !ended_) return message_rect_;
    if ((name == "resume" || (name == "begin" && ready_)) && resume_ != nullptr && resume_->is_visible()) return Rect2(resume_->get_position(), resume_->get_size());
    if ((name == "quit" || name == "exit") && quit_ != nullptr && (quit_->is_visible() || (ended_ && result_dialog_)))
        return Rect2(quit_->get_position(), quit_->get_size());
    if (name == "end_panel" && ended_) return panel_rect_;
    return std::nullopt;
}

std::string EawrBattleOverlay::report_json() const {
    std::ostringstream output;
    output << "{\"message\": ";
    if (message_ && !ended_) {
        output << "{\"result\": " << json(*message_ ? "victory" : "defeat")
               << ", \"text\": " << json(utf8(*message_ ? style_.win_text : style_.lose_text))
               << ", \"rect\": " << rect_json(message_rect_) << ", \"pixels\": " << message_pixels_ << "}";
    } else {
        output << "null";
    }
    output << ", \"production_countdowns\": [";
    for (std::size_t index = 0; index < lines_.size(); ++index)
        output << (index ? ", " : "") << json(utf8(lines_[index].text));
    output << "], \"begin_visible\": " << (ready_ ? "true" : "false")
           << ", \"quit_visible\": " << (quit_ && quit_->is_visible() ? "true" : "false")
           << ", \"authored_pause_shell\": " << (!style_.pause_meshes.empty() && style_.pause_text && style_.pause_button ? "true" : "false")
           << ", \"resume_rect\": " << rect_json(Rect2(resume_->get_position(), resume_->get_size()))
           << ", \"resume_enabled\": " << (resume_enabled_ ? "true" : "false")
           << ", \"paused_banner\": " << (paused_ && !ended_ ? "{\"text\": " + json(utf8(pause_notice_.is_empty() ? style_.paused_text : pause_notice_))
                                                                 + ", \"rect\": " + rect_json(banner_rect_) + "}"
                                                           : std::string("null"))
           << ", \"end_panel\": ";
    if (ended_) {
        bool picture_drawn = false;
        Rect2 picture_rect;
        std::string save_replay_text;
        if (result_dialog_) for (const auto& gadget : result_dialog_->gadgets) {
            if (gadget.id == "IDC_SAVE_REPLAY_BUTTON") {
                if (auto* button = Object::cast_to<EawrUiButton>(gadget.control)) save_replay_text = utf8(button->get_text());
                continue;
            }
            if (gadget.id != "IDC_BATTLE_VICTORY_IMAGE") continue;
            if (auto* image = Object::cast_to<TextureRect>(gadget.control)) {
                picture_drawn = image->is_visible_in_tree() && image->get_texture().is_valid();
                picture_rect = image->get_global_rect();
            }
        }
        output << "{\"title\": " << json(utf8(*ended_ ? style_.victory_title : style_.defeat_title))
               << ", \"rect\": " << rect_json(panel_rect_)
               << ", \"authored_dialog\": " << (result_dialog_ ? "true" : "false")
               << ", \"status\": " << json(results_.status_message)
               << ", \"picture\": " << json(results_.picture)
               << ", \"picture_drawn\": " << (picture_drawn ? "true" : "false")
               << ", \"picture_rect\": " << rect_json(picture_rect)
               << ", \"status_rect\": " << rect_json(Rect2(result_status_->get_position(), result_status_->get_size()))
               << ", \"losses_top\": " << result_losses_top_
               << ", \"quit_rect\": " << rect_json(Rect2(quit_->get_position(), quit_->get_size()))
               << ", \"save_replay_text\": " << json(save_replay_text) << "}";
    } else {
        output << "null";
    }
    output << ", \"resume_presses\": " << (resume_ ? resume_->presses() : 0)
           << ", \"quit_presses\": " << (quit_ ? quit_->presses() : 0) << "}";
    return output.str();
}

} // namespace eawr::presentation::godot_backend
