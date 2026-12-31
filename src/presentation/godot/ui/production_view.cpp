#include "eawr/core/json_text.hpp"
#include "production_view.hpp"
#include "queue_art.hpp"
#include "production_allocation.hpp"
#include "eawr/platform/game_heap.hpp"

#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <utility>
#include <new>

// The C++ allocation functions of the whole viewer library.
void* operator new(const std::size_t size) {
    if (auto* counter = eawr::presentation::godot_backend::production_allocation::counter) ++*counter;
    return eawr::platform::game_heap::take(size);
}
void* operator new[](const std::size_t size) { return ::operator new(size); }
void operator delete(void* memory) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete[](void* memory) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete(void* memory, std::size_t) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete[](void* memory, std::size_t) noexcept { eawr::platform::game_heap::give(memory); }

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;
using PackedVector2Array = production_allocation::PackedBuffer<godot::PackedVector2Array, Vector2>;
using PackedColorArray = production_allocation::PackedBuffer<godot::PackedColorArray, Color>;
using PackedVector3Array = production_allocation::PackedBuffer<godot::PackedVector3Array, Vector3>;
using PackedInt32Array = production_allocation::PackedBuffer<godot::PackedInt32Array, std::int32_t>;

constexpr const char* fallback_icon = "i_button_temporary.tga";
// PU-67: the pane's close button moves up 46 shell units per row the pane does not show.
constexpr float pane_row_height = 46.0F;
// PU-67: the pane's shell origin is the screen's top left, 100 shell units down.
constexpr double pane_top_offset = 100.0;
// PU-71: debug build's default component pulse, used by the pool notification.
constexpr double pulse_seconds = 0.5;
// PU-70: Selected_Alpha is a blend flag, not a duration. No XML fade-duration tag exists.
constexpr double press_seconds = presentation::ui::command_bar_press_fade_seconds;

[[nodiscard]] Rect2 rect2(const model::PixelRect& rect) {
    return Rect2(static_cast<float>(rect.x), static_cast<float>(rect.y), static_cast<float>(rect.width),
                 static_cast<float>(rect.height));
}

[[nodiscard]] std::string rect_json(const Rect2& rect) {
    std::ostringstream output;
    output << "[" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]";
    return output.str();
}

[[nodiscard]] std::string json(const std::string& text) {
    return eawr::core::json_quote_verbatim_controls(text);
}

[[nodiscard]] Color colour(const data::ui::Rgba8& rgba) {
    return Color(rgba.r / 255.0F, rgba.g / 255.0F, rgba.b / 255.0F, rgba.a / 255.0F);
}

[[nodiscard]] std::string numbered(const std::size_t value) {
    return (value < 10 ? "0" : "") + std::to_string(value);
}

} // namespace

EawrProductionPanel::EawrProductionPanel() {
    allocation_probe_ = OS::get_singleton()->has_environment("EAWR_HUD_ALLOCATION_TEST");
    set_mouse_filter(MOUSE_FILTER_STOP);
    set_focus_mode(FOCUS_NONE);
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
}

EawrProductionPanel::~EawrProductionPanel() {
    if (auto* rendering = RenderingServer::get_singleton(); rendering && additive_item_.is_valid()) {
        for (auto& art : button_art_) if (art.item.is_valid()) rendering->free_rid(art.item);
        for (auto& art : dial_art_) if (art.item.is_valid()) rendering->free_rid(art.item);
        rendering->free_rid(button_item_);
        rendering->free_rid(additive_item_);
    }
}

void EawrProductionPanel::setup(Setup setup) {
    setup_ = std::move(setup);
    tactical_credits_.font = setup_.credits_font;
    tactical_credits_.cell = setup_.credits_cell;
    tactical_population_.font = setup_.population_font;
    tactical_population_.cell = setup_.population_cell;
    tactical_tech_.font = setup_.tech_font;
    tactical_tech_.cell = setup_.tech_cell;
    if (setup_.reinforcement_counter) reinforcement_timer_.load(*setup_.reinforcement_counter, setup_.texture);
    if (setup_.garrison_respawn_counter) garrison_timer_.load(*setup_.garrison_respawn_counter, setup_.texture);
    if (setup_.population && setup_.texture) tactical_population_.icon = setup_.texture(setup_.population->icon);
    close_art_ = {};
    if (setup_.pane && setup_.pane->close && setup_.texture) {
        const auto& look = *setup_.pane->close;
        const std::array names{&look.normal, &look.mouse_over, &look.pressed};
        for (std::size_t state = 0; state < names.size(); ++state)
            if (!names[state]->empty()) close_art_[state] = setup_.texture(*names[state]);
    }
    auto* rendering = RenderingServer::get_singleton();
    if (!additive_item_.is_valid()) {
        // Keep the original ordering: base button, additive overlays, then text children.
        button_item_ = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(button_item_, get_canvas_item());
        rendering->canvas_item_set_draw_index(button_item_, -2); // the texts are at 0; equal indices have no order (HCB-09a)
        additive_item_ = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(additive_item_, get_canvas_item());
        rendering->canvas_item_set_draw_index(additive_item_, -1);
        Ref<CanvasItemMaterial> material;
        material.instantiate();
        material->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        additive_material_ = material;
        rendering->canvas_item_set_material(additive_item_, material->get_rid());
    }
    prepare_art();
    queue_texts_.clear();
    queue_counts_.clear();
    count_labels_.assign(setup_.queue.size(), CountLabel{});
    for (std::size_t index = 0; index < setup_.queue.size(); ++index) {
        queue_texts_.push_back(std::make_unique<KitText>());
        queue_counts_.push_back(std::make_unique<KitText>());
    }
    pool_texts_.clear();
    const std::size_t slots = setup_.pane ? setup_.pane->slots.size() : 0U;
    for (std::size_t index = 0; index < slots; ++index) pool_texts_.push_back(std::make_unique<KitText>());
    set_process(true);
    update_text();
    queue_redraw();
}

void EawrProductionPanel::show(const View& view, const double seconds) {
    const bool was_animating = flash_start_.has_value() || (pressed_seconds_ >= 0.0 && seconds_ - pressed_seconds_ < press_seconds);
    seconds_ = seconds;
    if (view.notifications != view_.notifications) {
        flashes_started_ += view.notifications > view_.notifications ? view.notifications - view_.notifications : 0U;
        flash_start_ = view.notification_seconds;
    }
    if (pane_open_ || !view.reinforcement_allowed || view.pool.empty()) flash_start_.reset();
    if (was_animating || flash_start_ || (pressed_seconds_ >= 0.0 && seconds_ - pressed_seconds_ < press_seconds)) queue_redraw();
    if (view == view_) return;
    for (const auto& queued : view.queue) {
        const auto old = std::find_if(view_.queue.begin(), view_.queue.end(),
            [&](const auto& previous) { return previous.component == queued.component; });
        if (old == view_.queue.end() || old->type != queued.type || old->hidden != queued.hidden) shadows_dirty_ = true;
        if (queued.component < queue_icons_.size() && (old == view_.queue.end() || old->type != queued.type))
            queue_icons_[queued.component] = icon_texture(queued.type);
    }
    hover_.invalidate_unless([&](const Hover& active) {
        if (!hover_target_) return false;
        if (active.queue) {
            return std::any_of(view.queue.begin(), view.queue.end(), [&](const QueueView& slot) {
                return slot.component == hover_target_->index && slot.entry_id == hover_target_->entry_id
                    && slot.type == active.type;
            });
        }
        if (!pane_open_ || !view.reinforcement_allowed) return false;
        const auto old = std::find_if(view_.pool.begin(), view_.pool.end(),
            [&](const PoolView& slot) { return slot.slot == hover_target_->index; });
        const auto current = std::find_if(view.pool.begin(), view.pool.end(),
            [&](const PoolView& slot) { return slot.slot == hover_target_->index; });
        return old != view_.pool.end() && current != view.pool.end() && *old == *current;
    });
    shadows_dirty_ |= view.queue.size() != view_.queue.size();
    view_ = view;
    // Motion and exit events own the pointer. A queue update can replace the purchase
    // under that component, but a progress tick must not re-hit-test a stationary hover.
    if (hover_target_ && hover_target_->kind == Hit::queue) refresh_hover();
    presentation::ui::apply_reinforcement_availability(view_.reinforcement_allowed,
        [this] { set_pane_open(false); }, [this] { dragging_pool_ = false; });
    update_text();
    queue_redraw();
}

void EawrProductionPanel::set_pane_open(const bool open) {
    if (open && !view_.reinforcement_allowed) return; // WR-07
    if (open == pane_open_) return;
    pane_open_ = open;
    hover_target_.reset();
    hover_.clear();
    hovered_close_ = false;
    if (open) flash_start_.reset();
    if (open && open_) open_(); // WR-07: closing and idempotent opens add no cue.
    ++toggles_;
    update_text();
    queue_redraw();
}

void EawrProductionPanel::press_reinforce() {
    if (!reinforce_enabled()) return;
    pressed_seconds_ = seconds_; // PU-70: the release starts selected mode.
    queue_redraw();
    set_pane_open(!pane_open_);
}

bool EawrProductionPanel::reinforce_enabled() const noexcept {
    return view_.reinforcement_allowed && !view_.pool.empty();
}

double EawrProductionPanel::flash_level() const noexcept {
    if (!flash_start_ || !reinforce_enabled() || pane_open_) return 0.0;
    const double elapsed = seconds_ - *flash_start_;
    if (elapsed < 0.0) return 0.0;
    return 1.0 - std::fmod(elapsed, pulse_seconds) / pulse_seconds;
}

Rect2 EawrProductionPanel::screen(const data::ui::ReferenceRect& rect) const {
    return rect2(model::shell_to_screen(rect, setup_.placement()));
}

model::ShellPlacement EawrProductionPanel::pane_placement() const {
    const model::ShellPlacement shell = setup_.placement();
    return {0.0, pane_top_offset * shell.scale, shell.scale};
}

Rect2 EawrProductionPanel::pane_screen(const data::ui::ReferenceRect& rect) const {
    return rect2(model::shell_to_screen(rect, pane_placement()));
}

data::ui::ReferenceRect EawrProductionPanel::close_rect() const {
    const auto& button = *setup_.pane->close;
    // PU-72: use the same texture-sized rectangle for drawing and mouse input.
    const Vector2 size = close_art_[0].is_valid() ? close_art_[0]->get_size() : Vector2();
    data::ui::ReferenceRect rect = close_art_[0].is_valid()
        ? model::button_quad(button, size.x, size.y) : button.rect;
    rect.y += static_cast<float>(model::pool_row_limit - 1 - view_.rows) * pane_row_height;
    return rect;
}

Ref<Texture2D> EawrProductionPanel::icon_texture(const std::string& type, std::string* name) const {
    std::string icon = setup_.icon ? setup_.icon(type) : std::string();
    if (icon.empty()) icon = fallback_icon;
    if (name != nullptr) *name = icon;
    return setup_.texture ? setup_.texture(icon) : Ref<Texture2D>();
}

std::optional<EawrProductionPanel::Target> EawrProductionPanel::target_at(const Vector2& point) const {
    if (!setup_.placement) return std::nullopt;
    if (pane_open_ && setup_.pane) {
        for (const PoolView& slot : view_.pool) {
            if (slot.slot < setup_.pane->slots.size() && pane_screen(setup_.pane->slots[slot.slot].rect).has_point(point)) {
                return Target{Hit::pool, slot.slot};
            }
        }
        if (setup_.pane->close && pane_screen(close_rect()).has_point(point)) return Target{Hit::close, 0};
    }
    for (const QueueView& queued : view_.queue) {
        if (queued.component < setup_.queue.size() && screen(setup_.queue[queued.component].button.rect).has_point(point)) {
            return Target{Hit::queue, queued.component, queued.entry_id};
        }
    }
    if (setup_.reinforce && screen(setup_.reinforce->rect).has_point(point)) return Target{Hit::reinforce, 0};
    return std::nullopt;
}

bool EawrProductionPanel::_has_point(const Vector2& point) const { return target_at(point).has_value() || on_pane_art(point); }

bool EawrProductionPanel::on_pane_art(const Vector2& point) const {
    if (!pane_open_ || !setup_.pane || !setup_.placement) return false;
    // The rectangle is pane art only when we draw the land fallback strip.
    if (!setup_.pane->population && pane_population_rect_.has_point(point)) return true;
    const model::ShellPlacement placement = pane_placement();
    const auto screen_point = [&placement](const data::ui::ShellVertex& vertex) {
        const model::ReferencePoint at = model::shell_point_to_screen(vertex.position.x, vertex.position.y, placement);
        return Vector2(static_cast<float>(at.x), static_cast<float>(at.y));
    };
    for (const model::HudShellMesh& mesh : setup_.pane->meshes[view_.rows]) {
        for (const data::ui::ShellTriangle& triangle : mesh.triangles) {
            const std::array corner{screen_point(triangle.vertices[0]), screen_point(triangle.vertices[1]),
                                    screen_point(triangle.vertices[2])};
            const float area = (corner[1] - corner[0]).cross(corner[2] - corner[0]);
            if (area == 0.0F) continue;
            bool inside = true;
            for (std::size_t edge = 0; edge < 3 && inside; ++edge)
                inside = (corner[(edge + 1) % 3] - corner[edge]).cross(point - corner[edge]) * area >= 0.0F;
            if (inside) return true;
        }
    }
    return false;
}

bool EawrProductionPanel::returns_drag(const Vector2& point) const {
    if (!setup_.placement) return false;
    if (setup_.reinforce && screen(setup_.reinforce->rect).has_point(point)) return true;
    if (!pane_open_ || !setup_.pane) return false;
    if (setup_.pane->close && pane_screen(close_rect()).has_point(point)) return true;
    // WR-10: the shown rows hold the first (rows + 1) * columns slots; an empty one of them takes the unit back too.
    const std::size_t shown = std::min<std::size_t>((view_.rows + 1U) * model::pool_columns, setup_.pane->slots.size());
    for (std::size_t slot = 0; slot < shown; ++slot)
        if (pane_screen(setup_.pane->slots[slot].rect).has_point(point)) return true;
    return false;
}

bool EawrProductionPanel::pointer_can_grab() const {
    if (!hover_target_ || hover_target_->kind != Hit::pool || !pane_open_ || dragging_pool_ || !setup_.pane
        || !is_visible_in_tree() || hover_target_->index >= setup_.pane->slots.size()
        || !setup_.pane->slots[hover_target_->index].drag_and_drop) return false;
    const auto found = std::find_if(view_.pool.begin(), view_.pool.end(),
        [&](const PoolView& slot) { return slot.slot == hover_target_->index; });
    return found != view_.pool.end() && found->enabled;
}

const EawrProductionPanel::Hover* EawrProductionPanel::hovered_entry() const {
    return !dragging_pool_ && is_visible_in_tree() ? hover_.get() : nullptr;
}

void EawrProductionPanel::refresh_hover() {
    if (!hover_target_ || dragging_pool_ || !is_visible_in_tree()) { hover_.clear(); return; }
    if (hover_target_->kind == Hit::pool && pane_open_) {
        const auto found = std::find_if(view_.pool.begin(), view_.pool.end(),
            [&](const PoolView& slot) { return slot.slot == hover_target_->index; });
        if (found != view_.pool.end()) {
            hover_.publish((std::uint64_t{1} << 60U) | found->slot, found->type, false);
            return;
        }
    } else if (hover_target_->kind == Hit::queue) {
        const auto found = std::find_if(view_.queue.begin(), view_.queue.end(), [&](const QueueView& slot) {
            return slot.component == hover_target_->index;
        });
        if (found == view_.queue.end()) hover_target_.reset();
        else hover_target_->entry_id = found->entry_id;
        if (found != view_.queue.end() && found->entry_id) {
            hover_.publish((std::uint64_t{1} << 59U) | found->entry_id, found->type, true, found->refund);
            return;
        }
    }
    hover_.clear();
}

void EawrProductionPanel::_gui_input(const Ref<InputEvent>& event) {
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
        const auto target = target_at(motion->get_position());
        hover_target_ = dragging_pool_ ? std::nullopt : target;
        refresh_hover();
        const bool hovered = target && target->kind == Hit::reinforce;
        if (hovered != hovered_reinforce_) { hovered_reinforce_ = hovered; queue_redraw(); }
        const bool close = target && target->kind == Hit::close;
        if (close != hovered_close_) { hovered_close_ = close; queue_redraw(); }
    }
    // WR-11..15: GUI retains the pressed pool slot's drag even outside its rectangle.
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr()); motion && dragging_pool_) {
        accept_event();
        if (drag_move_) drag_move_(motion->get_global_position());
        return;
    }
    const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
    // WR-X01: Godot retains pool drags in this GUI, including wheel events.
    // Claim the release too, so this gesture cannot also reach camera zoom.
    if (button && dragging_pool_ && (button->get_button_index() == MOUSE_BUTTON_WHEEL_UP ||
                                    button->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN)) {
        accept_event();
        if (button->is_pressed() && drag_wheel_) {
            const double direction = button->get_button_index() == MOUSE_BUTTON_WHEEL_UP ? 1.0 : -1.0;
            drag_wheel_(direction * button->get_factor());
        }
        return;
    }
    if (button == nullptr || (button->get_button_index() != MOUSE_BUTTON_LEFT && button->get_button_index() != MOUSE_BUTTON_RIGHT)) return;
    accept_event();
    const auto target = target_at(button->get_position());
    const bool right = button->get_button_index() == MOUSE_BUTTON_RIGHT;
    // WR-96: the right button acts on the unit at the pointer; the left button's drag goes on.
    if (right && dragging_pool_) {
        if (drag_right_) drag_right_(button->get_global_position(), button->is_pressed());
        return;
    }
    if (button->is_pressed()) {
        hover_target_.reset();
        hover_.clear();
        pressed_ = target;
        pressed_right_ = right;
        if (target && target->kind == Hit::close && !right) queue_redraw();
        // PU-68: a press on a pool slot starts placing its type (FoC drags from the press).
        if (target && target->kind == Hit::pool && !right) {
            const auto slot = std::find_if(view_.pool.begin(), view_.pool.end(),
                [&](const PoolView& shown) { return shown.slot == target->index; });
            if (slot != view_.pool.end() && slot->enabled && view_.reinforcement_allowed && pick_) {
                ++picks_;
                pick_(target->index);
                dragging_pool_ = true;
                if (drag_move_) drag_move_(button->get_global_position());
            }
        }
        return;
    }
    const auto pressed = pressed_;
    pressed_.reset();
    if (pressed && pressed->kind == Hit::close) queue_redraw();
    if (pressed_right_ != right) return;
    if (dragging_pool_) {
        dragging_pool_ = false;
        if (drag_drop_) drag_drop_(button->get_global_position());
        return;
    }
    if (!target || !pressed || pressed->kind != target->kind || pressed->index != target->index) return;
    switch (target->kind) {
    case Hit::queue:
        // PU-63: left click leaves the queue alone; right release cancels and refunds.
        hover_target_ = target;
        refresh_hover();
        if (right && pressed->entry_id) { ++cancels_; if (cancel_) cancel_(pressed->index, pressed->entry_id); }
        break;
    case Hit::reinforce:
        if (!right) press_reinforce();
        break;
    case Hit::close: if (!right) set_pane_open(false); break;
    case Hit::pool: break;
    }
}

void EawrProductionPanel::draw_text(KitText& text, const TextFont& font, const String& value, const Rect2& box,
                                    const HorizontalAlignment align, const data::ui::Rgba8& rgba, const std::int32_t points,
                                    const bool outline, const bool emboss) {
    if (!setup_.space || !setup_.placement) return;
    const model::FontPixels pixels = model::font_pixels({points, false, 1.0}, model::font_screen_height(setup_.space()));
    KitTextStyle style;
    style.font = font.font;
    style.size = pixels.glyph_height;
    style.top = style.bottom = colour(rgba);
    style.outline = outline;
    style.emboss = emboss;
    if (font.cell) {
        const model::TextCell cell = font.cell(pixels.glyph_height);
        style.cell_ascent = cell.ascent;
        style.cell_descent = cell.descent;
    }
    text.draw(*this, style, value, box, align, true, false, static_cast<float>(setup_.placement().scale), 1.0F);
}

void EawrProductionPanel::update_text() {
    if (!setup_.placement || !setup_.space) return;
    // PU-64: the front's percentage on the queue's text slot, at the bone plus Text_Offset.
    for (std::size_t component = 0; component < setup_.queue.size(); ++component) {
        const model::HudQueueSlot& look = setup_.queue[component];
        const auto queued = std::find_if(view_.queue.begin(), view_.queue.end(),
            [component](const QueueView& shown) { return shown.component == component; });
        String value;
        if (queued != view_.queue.end() && queued->percent && look.text) value = String(queued->percent->c_str());
        const assets::Vec2f at{look.button.origin.x + look.text_offset.x, look.button.origin.y + look.text_offset.y};
        draw_text(*queue_texts_[component], setup_.queue_fonts[component], value, screen({at.x - 25.0F, at.y - 6.0F, 50.0F, 12.0F}),
                  HORIZONTAL_ALIGNMENT_CENTER, look.colour, look.point_size, look.outline);
        const auto hidden = queued == view_.queue.end() ? 0U : queued->hidden;
        const auto repeats = queued == view_.queue.end() || queued->count < 2 ? 0U : queued->count;
        const bool more = hidden != 0;
        auto box = screen(look.button.rect);
        if (!more) box.size.y *= 0.45F;
        auto& label = count_labels_[component];
        if (label.valid && label.count == repeats && label.hidden == hidden && label.box == box) continue;
        label = {repeats, hidden, box, true};
        String count;
        if (more) count = String("+") + String::num_int64(static_cast<int64_t>(queued->hidden));
        else if (queued != view_.queue.end() && queued->count > 1)
            count = String::utf8("\xc3\x97") + String::num_int64(static_cast<int64_t>(queued->count));
        draw_text(*queue_counts_[component], setup_.queue_fonts[component], count, box,
                  more ? HORIZONTAL_ALIGNMENT_CENTER : HORIZONTAL_ALIGNMENT_RIGHT,
                  {255, 255, 255, 255}, std::max(look.point_size, more ? 14 : 11), true);
    }
    // PU-65: the whole credits, right-justified at the bone plus Text_Offset.
    if (setup_.credits) {
        // #9403: the same authored readout as the population row: icon, font, colour and offsets from Text_Credits_tactical.
        const std::string& shown = !view_.credits_shown.empty() ? view_.credits_shown : view_.credits.value_or(std::string());
        tactical_credits_.update(*this, *setup_.credits, String::utf8(shown.c_str()), setup_.placement(), setup_.space());
    }
    if (setup_.population) tactical_population_.update(*this, *setup_.population,
        String::utf8(view_.tactical_population.c_str()), setup_.placement(), setup_.space());
    tech_text_ = view_.tactical_tech ? model::tactical_tech_text(setup_.tech_label, *view_.tactical_tech) : std::string{};
    // The left-aligned land label shares a row with the right-aligned credit readout.
    const bool land_credits = view_.tactical_tech && !view_.tactical_tech->space && setup_.credits;
    if (setup_.tactical_tech) tactical_tech_.update(*this, *setup_.tactical_tech,
        String::utf8(tech_text_.c_str()), setup_.placement(), setup_.space(), 1.0F, false,
        land_credits ? &tactical_credits_.text_rect : nullptr);
    // PU-66: the pool slots' "x<n>" and the population, on the open pane only.
    pane_population_rect_ = {};
    if (setup_.pane) {
        const model::HudReinforcePane& pane = *setup_.pane;
        if (pane.close && pane.close_text) {
            const auto& label = *pane.close_text;
            auto box = close_rect();
            box.x += label.text_offset.x;
            box.y += label.text_offset.y;
            draw_text(close_text_, setup_.close_font, pane_open_ ? String(pane.close_label.c_str()) : String(), pane_screen(box),
                      HORIZONTAL_ALIGNMENT_CENTER, label.text.colour, label.text.point_size,
                      label.text.outline, label.text.emboss);
        }
        for (std::size_t slot = 0; slot < pane.slots.size(); ++slot) {
            const auto shown = std::find_if(view_.pool.begin(), view_.pool.end(),
                [slot](const PoolView& view) { return view.slot == slot; });
            String value;
            if (pane_open_ && shown != view_.pool.end()) value = String(shown->text.c_str());
            const auto& look = pane.slots[slot];
            const assets::Vec2f at{look.origin.x + pane.slot_text_offset.x, look.origin.y + pane.slot_text_offset.y};
            const model::PixelRect box = model::shell_to_screen({at.x - 20.0F, at.y - 6.0F, 40.0F, 12.0F}, pane_placement());
            draw_text(*pool_texts_[slot], setup_.pool_font, value, rect2(box), HORIZONTAL_ALIGNMENT_CENTER, pane.slot_colour,
                      pane.slot_point_size, true);
        }
        if (pane.population) {
            const auto& look = *pane.population;
            const String value = pane_open_ ? String(view_.population.c_str()) : String();
            const float x = look.text.rect.x + look.text.rect.width + look.text_offset.x;
            const float y = look.text.rect.y + look.text.rect.height / 2.0F + look.text_offset.y;
            if (!value.is_empty()) pane_population_rect_ = pane_screen({x, y - 6.0F, 60.0F, 12.0F});
            draw_text(population_text_, setup_.pane_population_font, value, pane_population_rect_,
                      HORIZONTAL_ALIGNMENT_LEFT, look.text.colour, look.text.point_size, look.text.outline);
            // #7190: a refused drop names its reason under the population, while the pane is open.
            const String refusal = pane_open_ ? String::utf8(view_.refusal.c_str()) : String();
            draw_text(refusal_text_, setup_.pane_population_font, refusal, rect2(model::shell_to_screen({x - 40.0F, y + 8.0F, 220.0F, 12.0F}, pane_placement())),
                      HORIZONTAL_ALIGNMENT_LEFT, look.text.colour, look.text.point_size, look.text.outline);
        } else if (setup_.land_population_header && pane.slots.size() >= model::pool_columns) {
            const auto& first = pane.slots.front().rect;
            const auto& last = pane.slots[model::pool_columns - 1].rect;
            const float top = first.y + first.height;
            const String value = pane_open_ ? String(view_.population.c_str()) : String();
            if (!value.is_empty())
                pane_population_rect_ = pane_screen({first.x, top, last.x + last.width - first.x, 14.0F});
            draw_text(population_text_, setup_.pool_font, value, pane_population_rect_, HORIZONTAL_ALIGNMENT_CENTER,
                      pane.slot_colour, pane.slot_point_size, true);
        }
    }
}

bool EawrProductionPanel::pane_scrolls() const {
    return setup_.pane && std::ranges::any_of(setup_.pane->meshes[view_.rows], &model::HudShellMesh::scrolls);
}

void EawrProductionPanel::_notification(const int what) {
    if (what == NOTIFICATION_MOUSE_EXIT || what == NOTIFICATION_VISIBILITY_CHANGED || what == NOTIFICATION_RESIZED) {
        hover_target_.reset();
        hover_.clear();
    }
    if (what == NOTIFICATION_MOUSE_EXIT && hovered_close_) {
        hovered_close_ = false;
        queue_redraw();
    }
    if (what == NOTIFICATION_MOUSE_EXIT && hovered_reinforce_) {
        hovered_reinforce_ = false;
        queue_redraw();
    }
    if (what != NOTIFICATION_PROCESS || !setup_.placement) return;
    if (allocation_probe_) queue_redraw();
    if (pane_open_ && pane_scrolls()) {
        // HCB-M1, HCB-M4: a scrolled UV leaves 0..1, so the panel repeats its textures while such art is shown.
        effect_time_ = model::advance_shell_effect_time(effect_time_, get_process_delta_time());
        set_texture_repeat(TEXTURE_REPEAT_ENABLED);
        queue_redraw();
    }
    const Vector2 size = get_size();
    if (size != laid_out_) {
        laid_out_ = size;
        shadows_dirty_ = true;
        update_text();
        queue_redraw();
    }
    if (!view_.queue.empty() && view_.queue.front().stacked) {
        shadow_delay_ -= get_process_delta_time();
        if (shadows_dirty_ || shadow_delay_ <= 0.0) update_queue_shadows();
    }
}

void EawrProductionPanel::update_queue_shadows() {
    namespace tray = model::build_tray;
    shadow_delay_ = 0.25;
    auto& behind = shadow_probe_;
    behind.clear();
    const auto offset = get_global_position();
    const float ui = static_cast<float>(setup_.placement().scale);
    queue_art::collect_behind(*get_parent(), this, offset.y + get_size().y, Vector2(640, 356) * ui, behind);
    if (!shadows_dirty_ && behind == queue_behind_) return;
    shadows_dirty_ = false;
    queue_behind_ = behind;
    queue_shadows_.clear();
    constexpr auto pad = static_cast<float>(tray::queue_shadow_pad);
    for (const auto& queued : view_.queue) {
        if (queued.hidden || queued.component >= queue_icons_.size()) continue;
        const auto& icon = queue_icons_[queued.component];
        if (icon.is_null()) continue;
        const auto size = icon->get_size();
        const auto box = screen(model::button_quad(setup_.queue[queued.component].button, size.x, size.y));
        const int width = static_cast<int>(std::lround(box.size.x));
        const int height = static_cast<int>(std::lround(box.size.y));
        if (width <= 0 || height <= 0) continue;
        const auto origin = (box.position - Vector2(pad, pad - 1.0F)).round();
        const Rect2 reach(origin + offset, box.size + Vector2(2 * pad, 2 * pad));
        std::vector<tray::Box> boxes;
        for (const auto& rect : queue_behind_) {
            if (!rect.intersects(reach)) continue;
            const auto position = rect.position - reach.position;
            boxes.push_back({position.x, position.y, rect.size.x, rect.size.y});
        }
        if (boxes.empty()) continue;
        const auto alpha = queue_art::read_alpha(icon, width, height);
        if (!alpha.empty()) queue_shadows_.push_back({queue_art::shadow(alpha, width, height, boxes), origin});
    }
    queue_redraw();
}

void EawrProductionPanel::prepare_art() {
    auto* rendering = RenderingServer::get_singleton();
    for (auto& art : button_art_) {
        if (art.item.is_valid()) rendering->free_rid(art.item);
        art = {};
    }
    for (auto& art : dial_art_) if (art.item.is_valid()) rendering->free_rid(art.item);
    dial_art_.clear();
    queue_shadows_.clear();
    shadows_dirty_ = true;
    queue_icons_.clear();
    queue_icons_.resize(setup_.queue.size());
    art_placement_.reset();
    if (setup_.reinforce && setup_.texture) {
        const auto& look = *setup_.reinforce;
        const std::array<const std::string*, 6> names{
            &look.blank, &look.normal, &look.disabled, &look.mouse_over, &look.pressed, &look.flash};
        for (std::size_t layer = 0; layer < names.size(); ++layer) {
            if (names[layer]->empty()) continue;
            auto& art = button_art_[layer];
            art.texture = setup_.texture(*names[layer]);
            if (art.texture.is_null()) continue;
            art.item = rendering->canvas_item_create();
            const bool additive = layer == 3 || layer == 5 || (layer == 4 && !look.selected_alpha);
            rendering->canvas_item_set_parent(art.item, additive ? additive_item_ : button_item_);
            if (additive) rendering->canvas_item_set_material(art.item, additive_material_->get_rid());
        }
    }
    dial_renderer_.prepare<PackedVector3Array, PackedVector2Array, PackedInt32Array>();
    dial_art_.resize(setup_.queue.size());
    for (std::size_t index = 0; index < dial_art_.size(); ++index) {
        auto& art = dial_art_[index];
        if (setup_.queue[index].build.empty() || !setup_.texture) continue;
        art.texture = setup_.texture(setup_.queue[index].build);
        if (art.texture.is_null()) continue;
        art.material = dial_renderer_.material();
        art.item = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(art.item, additive_item_);
        rendering->canvas_item_set_material(art.item, art.material->get_rid());
        dial_renderer_.submit(*rendering, art.item, art.texture);
        rendering->canvas_item_set_visible(art.item, false);
    }
}

void EawrProductionPanel::place_art() {
    const auto placement = setup_.placement();
    if (art_placement_ && *art_placement_ == placement) return;
    art_placement_ = placement;
    ++art_builds_;
    auto* rendering = RenderingServer::get_singleton();
    if (setup_.reinforce) {
        for (auto& art : button_art_) {
            if (!art.item.is_valid()) continue;
            const auto size = art.texture->get_size();
            rendering->canvas_item_clear(art.item);
            rendering->canvas_item_add_texture_rect(art.item,
                screen(model::button_quad(*setup_.reinforce, size.x, size.y)), art.texture->get_rid());
        }
    }
    for (std::size_t index = 0; index < dial_art_.size(); ++index) {
        auto& art = dial_art_[index];
        if (!art.item.is_valid()) continue;
        const auto size = art.texture->get_size();
        const auto quad = screen(model::button_quad(setup_.queue[index].button, size.x, size.y));
        rendering->canvas_item_set_transform(art.item,
            Transform2D(Vector2(quad.size.x, 0), Vector2(0, quad.size.y), quad.position));
    }
}

void EawrProductionPanel::show_button(const std::size_t layer, const bool visible, const float level, const bool shifted) {
    const auto& art = button_art_[layer];
    if (!art.item.is_valid()) return;
    auto* rendering = RenderingServer::get_singleton();
    rendering->canvas_item_set_visible(art.item, visible);
    rendering->canvas_item_set_modulate(art.item, Color(level, level, level, 1));
    const auto shift = shifted ? static_cast<float>(art_placement_->scale) : 0.0F;
    rendering->canvas_item_set_transform(art.item, Transform2D(0, Vector2(shift, shift)));
}

void EawrProductionPanel::draw_dial(const std::size_t component, const double completion) {
    auto& art = dial_art_[component];
    if (!art.item.is_valid() || completion >= 1.0) return;
    BuildQueueDialRenderer::set_percent(art.material,
        static_cast<int>(std::clamp(completion, 0.0, 1.0) * 100.0));
    RenderingServer::get_singleton()->canvas_item_set_visible(art.item, true);
    ++dials_drawn_;
}

void EawrProductionPanel::_draw() {
    if (!setup_.placement || !setup_.texture) return;
    tactical_population_.draw_icon(*this);
    // HCB-62: this row is placed from the viewport's top-left, independently
    // of the lower-left tactical shell and its selected-unit card slots.
    const auto timer_space = setup_.space();
    const float timer_scale = static_cast<float>(timer_space.scale);
    Vector2 timer_centre(30.0F * timer_scale, 60.0F * timer_scale);
    if (setup_.garrison_respawn_counter) {
        // HCB-62 (legacy #3808): the original creates, places, shows and updates the garrison respawn
        // indicator but never renders it, so nothing is drawn here. Its row slot stays: once the
        // indicator exists, the next timer sits one scaled icon width (plus 5) to its right.
        garrison_timer_created_ = garrison_timer_created_ || view_.garrison_progress.has_value();
        if (garrison_timer_created_ && garrison_timer_.icon.is_valid()) timer_centre.x +=
            (static_cast<float>(garrison_timer_.icon->get_width()) * setup_.garrison_respawn_counter->button.scale + 5.0F) * timer_scale;
    }
    if (setup_.reinforcement_counter) reinforcement_timer_.draw(*this, *setup_.reinforcement_counter,
        timer_centre, timer_space.scale, view_.reinforcement_progress);
    close_art_rect_.reset();
    RenderingServer::get_singleton()->canvas_item_clear(additive_item_);
    reinforce_drawn_ = flash_drawn_ = false;
    dials_drawn_ = 0;
    place_art();
    ++art_frames_;
    std::size_t allocations{};
    std::size_t buffers{};
    {
        production_allocation::Scope allocation_scope(allocations, buffers);
        for (const auto& art : dial_art_) if (art.item.is_valid()) RenderingServer::get_singleton()->canvas_item_set_visible(art.item, false);
        // PU-70: always-visible layered button at the shell's b_reinforcement bone.
        if (setup_.reinforce) {
            const auto& look = *setup_.reinforce;
            const auto press_level = 1.0 - (seconds_ - pressed_seconds_) / press_seconds;
            const bool enabled = reinforce_enabled();
            const bool pressed = enabled && press_level > 0.0 && press_level <= 1.0;
            const bool shifted = pressed && look.click_shift;
            reinforce_selected_drawn_ = pressed;
            reinforce_shifted_ = shifted;
            reinforce_hover_drawn_ = enabled && hovered_reinforce_ && !pressed;
            const auto level = flash_level();
            show_button(0, true, 1, shifted);
            show_button(1, true, 1, shifted);
            show_button(2, !enabled, 1, shifted);
            show_button(3, reinforce_hover_drawn_, 1, shifted);
            show_button(4, pressed, static_cast<float>(press_level), shifted);
            show_button(5, level > 0.0, static_cast<float>(level), shifted);
            reinforce_drawn_ = button_art_[1].texture.is_valid();
            flash_drawn_ = level > 0.0 && button_art_[5].texture.is_valid();
            if (flash_drawn_) ++flash_frames_;
        }
        if (!shadows_dirty_ && !view_.queue.empty() && view_.queue.front().stacked)
            for (const auto& shadow : queue_shadows_) draw_texture(shadow.texture, shadow.origin);
        // PU-63: the queued types' icons at texture size around the bone, tinted.
        for (const QueueView& queued : view_.queue) {
            if (queued.hidden || queued.component >= setup_.queue.size()) continue;
            const model::HudQueueSlot& look = setup_.queue[queued.component];
            const Ref<Texture2D>& texture = queue_icons_[queued.component];
            if (texture.is_null()) continue;
            const Vector2 size = texture->get_size();
            const Rect2 quad = screen(model::button_quad(look.button, size.x, size.y));
            // Presentation policy for incomplete mods: keep the icon visible without a tint.
            draw_texture_rect(texture, quad, false, setup_.queue_tint ? colour(*setup_.queue_tint) : Color(1, 1, 1, 1));
            // PU-64: only a front entry has percentage text and the remaining-sector veil.
            if (queued.percent && !look.build.empty()) draw_dial(queued.component, queued.progress);
        }
    }
    if (art_frames_ > 1) {
        ++warmed_art_frames_;
        art_allocations_ += allocations;
        art_buffer_work_ += buffers;
    }
    // PU-66, PU-67: the open pane: its art, the pool icons (greyed when they do not fit), the close
    // button and the population icon.
    if (!pane_open_ || !setup_.pane) return;
    const model::HudReinforcePane& pane = *setup_.pane;
    const model::ShellPlacement placement = pane_placement();
    for (const model::HudShellMesh& mesh : pane.meshes[view_.rows]) {
        const Ref<Texture2D> texture = setup_.texture(mesh.texture);
        if (texture.is_null()) continue;
        for (const data::ui::ShellTriangle& triangle : mesh.triangles) {
            PackedVector2Array points;
            PackedVector2Array uvs;
            PackedColorArray colours;
            for (const auto& vertex : triangle.vertices) {
                const model::ReferencePoint point = model::shell_point_to_screen(vertex.position.x, vertex.position.y, placement);
                points.push_back(Vector2(static_cast<float>(point.x), static_cast<float>(point.y)));
                const auto uv = model::scrolled_shell_uv(vertex.uv, mesh.uv_scroll_rate, effect_time_);
                uvs.push_back(Vector2(uv.x, uv.y));
                colours.push_back(Color(1, 1, 1, 1));
            }
            draw_polygon(points, colours, uvs, texture);
        }
    }
    for (const PoolView& slot : view_.pool) {
        if (slot.slot >= pane.slots.size()) continue;
        const Ref<Texture2D> texture = icon_texture(slot.type);
        if (texture.is_null()) continue;
        const Vector2 size = texture->get_size();
        const Rect2 quad = rect2(model::shell_to_screen(model::button_quad(pane.slots[slot.slot], size.x, size.y), placement));
        draw_texture_rect(texture, quad, false, slot.enabled ? Color(1, 1, 1, 1) : Color(0.5F, 0.5F, 0.5F, 1.0F));
    }
    if (pane.close && !pane.close->normal.empty()) {
        // PU-72: this component swaps its authored normal, hover and pressed art.
        const bool pressed = pressed_ && pressed_->kind == Hit::close && !pressed_right_;
        const std::size_t state = pressed ? 2U : hovered_close_ ? 1U : 0U;
        const Ref<Texture2D>& texture = close_art_[state].is_valid() ? close_art_[state] : close_art_[0];
        if (texture.is_valid()) {
            model::HudShellButton look = *pane.close;
            look.origin.y += static_cast<float>(model::pool_row_limit - 1 - view_.rows) * pane_row_height;
            const Vector2 size = texture->get_size();
            const Rect2 quad = rect2(model::shell_to_screen(model::button_quad(look, size.x, size.y), placement));
            close_art_rect_ = quad;
            if (state != 0 && !pane.close_swap_texture && close_art_[0].is_valid()) {
                const Vector2 normal_size = close_art_[0]->get_size();
                draw_texture_rect(close_art_[0], rect2(model::shell_to_screen(
                    model::button_quad(look, normal_size.x, normal_size.y), placement)), false);
                RenderingServer::get_singleton()->canvas_item_add_texture_rect(additive_item_, quad, texture->get_rid());
            } else draw_texture_rect(texture, quad, false);
        }
    }
    if (pane.population && !pane.population->icon.empty()) {
        const Ref<Texture2D> icon = setup_.texture(pane.population->icon);
        if (icon.is_valid()) {
            const auto& rect = pane.population->text.rect;
            const Vector2 size = icon->get_size();
            const float x = rect.x + rect.width / 2.0F - size.x / 2.0F;
            const float y = rect.y + rect.height / 2.0F - size.y / 2.0F;
            draw_texture_rect(icon, rect2(model::shell_to_screen({x, y, size.x, size.y}, placement)), false);
        }
    }
    if (!pane.population && pane_population_rect_.has_area())
        draw_rect(pane_population_rect_, Color(0.08F, 0.10F, 0.12F, 0.92F));
}

std::optional<Rect2> EawrProductionPanel::control_rect(const std::string& name) const {
    if (!setup_.placement) return std::nullopt;
    for (std::size_t component = 0; component < setup_.queue.size(); ++component) {
        if (name == "tqueue" + numbered(component)) return screen(setup_.queue[component].button.rect);
    }
    if (setup_.reinforce && name == setup_.reinforce->name) return screen(setup_.reinforce->rect);
    if (setup_.pane && pane_open_) {
        if (setup_.pane->close && name == "r_close") return pane_screen(close_rect());
        for (std::size_t slot = 0; slot < setup_.pane->slots.size(); ++slot) {
            const std::string slot_name = "r_" + numbered(slot / model::pool_columns) + numbered(slot % model::pool_columns);
            if (name == slot_name) return pane_screen(setup_.pane->slots[slot].rect);
        }
    }
    return std::nullopt;
}

std::string EawrProductionPanel::report_json() const {
    std::ostringstream output;
    output << "{\"queue_slots\": " << setup_.queue.size() << ", \"pane_slots\": "
           << (setup_.pane ? setup_.pane->slots.size() : 0U) << ", \"pane_open\": " << (pane_open_ ? "true" : "false")
           << ", \"toggles\": " << toggles_ << ", \"cancels\": " << cancels_ << ", \"picks\": " << picks_
           << ", \"hover_publications\": " << hover_.publications()
           << ", \"reinforce_drawn\": " << (reinforce_drawn_ ? "true" : "false")
           << ", \"reinforce_enabled\": " << (reinforce_enabled() ? "true" : "false")
           << ", \"reinforce_selected\": " << (reinforce_selected_drawn_ ? "true" : "false")
           << ", \"reinforce_shifted\": " << (reinforce_shifted_ ? "true" : "false")
           << ", \"reinforce_hover\": " << (reinforce_hover_drawn_ ? "true" : "false")
           << ", \"flash_drawn\": " << (flash_drawn_ ? "true" : "false")
           << ", \"flash_continuous\": true, \"flash_period_seconds\": " << pulse_seconds
           << ", \"flashes_started\": " << flashes_started_
           << ", \"flash_frames\": " << flash_frames_ << ", \"dials_drawn\": " << dials_drawn_
           << ", \"flash_level\": " << flash_level()
           << ", \"art_builds\": " << art_builds_ << ", \"art_frames\": " << art_frames_
           << ", \"warmed_art_frames\": " << warmed_art_frames_ << ", \"art_allocations\": " << art_allocations_
           << ", \"art_buffer_work\": " << art_buffer_work_
           << ", \"credits\": " << (view_.credits ? json(*view_.credits) : std::string("null"))
           << ", \"population\": " << json(view_.population)
           << ", \"pane_population_rect\": " << rect_json(pane_population_rect_)
           << ", \"tactical_population\": " << json(view_.tactical_population)
           << ", \"tactical_credits_rect\": " << rect_json(tactical_credits_.text_rect)
           << ", \"credits_shown\": " << json(view_.credits_shown)
           << ", \"tactical_population_rect\": " << rect_json(tactical_population_.text_rect)
           << ", \"tactical_population_icon_rect\": " << rect_json(tactical_population_.icon_rect)
           << ", \"tactical_tech\": " << json(tech_text_)
           << ", \"tactical_tech_rect\": " << rect_json(tactical_tech_.text_rect)
           << ", \"garrison_timer_progress\": " << (view_.garrison_progress ? std::to_string(*view_.garrison_progress) : "null")
           << ", \"reinforcement_timer_progress\": " << (view_.reinforcement_progress ? std::to_string(*view_.reinforcement_progress) : "null")
           << ", \"reinforcement_timer_rect\": " << rect_json(reinforcement_timer_.icon_rect)
           << ", \"queue\": [";
    for (std::size_t index = 0; index < view_.queue.size(); ++index) {
        const QueueView& queued = view_.queue[index];
        std::string icon;
        const Ref<Texture2D> texture = icon_texture(queued.type, &icon);
        output << (index ? ", " : "") << "{\"component\": " << queued.component << ", \"type\": " << json(queued.type)
               << ", \"icon\": " << json(icon) << ", \"icon_drawn\": " << (texture.is_valid() ? "true" : "false")
               << ", \"count\": " << queued.count << ", \"hidden\": " << queued.hidden
               << ", \"progress\": " << queued.progress << ", \"percent\": "
               << (queued.percent ? json(*queued.percent) : std::string("null"));
        if (const auto rect = control_rect("tqueue" + numbered(queued.component))) output << ", \"rect\": " << rect_json(*rect);
        output << "}";
    }
    output << "], \"pool\": [";
    for (std::size_t index = 0; index < view_.pool.size(); ++index) {
        const PoolView& slot = view_.pool[index];
        output << (index ? ", " : "") << "{\"slot\": " << slot.slot << ", \"type\": " << json(slot.type)
               << ", \"text\": " << json(slot.text) << ", \"enabled\": " << (slot.enabled ? "true" : "false");
        const std::string name = "r_" + numbered(slot.slot / model::pool_columns) + numbered(slot.slot % model::pool_columns);
        if (const auto rect = control_rect(name)) output << ", \"rect\": " << rect_json(*rect);
        output << "}";
    }
    output << "]";
    if (setup_.reinforce) {
        if (const auto rect = control_rect(setup_.reinforce->name)) output << ", \"reinforce_rect\": " << rect_json(*rect);
    }
    if (setup_.pane) {
        output << ", \"pane_rows\": " << view_.rows + 1
               << ", \"close_text_key\": " << json(setup_.pane->close_text_key)
               << ", \"close_label\": " << json(setup_.pane->close_label);
        output << ", \"pane_meshes\": [";
        const auto& meshes = setup_.pane->meshes[view_.rows];
        for (std::size_t index = 0; index < meshes.size(); ++index)
            output << (index ? ", " : "") << json(meshes[index].name);
        output << "]";
    }
    if (const auto rect = control_rect("r_close")) {
        output << ", \"close_rect\": " << rect_json(*rect);
    }
    if (close_art_rect_) output << ", \"close_art_rect\": " << rect_json(*close_art_rect_);
    output << "}";
    return output.str();
}

} // namespace eawr::presentation::godot_backend
