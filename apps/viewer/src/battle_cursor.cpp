#include "battle_cursor.hpp"
#include "settings_store.hpp"
#include "ui/theme_builder.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/ui/cursors.hpp"
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/variant/rect2i.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace {
// CU-13: a GUI drag switches the OS pointer to the engine's drop shapes; the game's pointer covers them too, so a drag
// keeps the hand (the original has one pointer whatever the GUI does).
constexpr Input::CursorShape pointer_shapes[] = {Input::CURSOR_ARROW, Input::CURSOR_CAN_DROP, Input::CURSOR_FORBIDDEN};
// The OS pointer is one process-wide thing: whichever BattleCursor installed last holds it. A cursor that lost it must not
// clear it when it suspends (the front end's pointer hands over to a battle's and takes it back, in either order).
const BattleCursor* pointer_holder = nullptr;
void install(Input& input, const Ref<Resource>& image, const Vector2 hot) {
    for (const auto shape : pointer_shapes) input.set_custom_mouse_cursor(image, shape, hot);
}
} // namespace
bool BattleCursor::holds_pointer() const noexcept { return pointer_holder == this; }
BattleCursor::~BattleCursor() {
    // The host node frees its children first when this cursor is a member of the host (the menu's): only free a layer that is still there.
    if (capture_layer_ != nullptr && UtilityFunctions::is_instance_id_valid(capture_layer_id_)) memdelete(capture_layer_);
    suspend();
}
void BattleCursor::suspend() {
    // A pending rescale invalidates the frame but still owns the OS pointer.
    if (holds_pointer()) {
        if (auto* input = Input::get_singleton()) install(*input, Ref<Resource>{}, {});
        pointer_holder = nullptr;
    }
    installed_ = false;
}
void BattleCursor::prepare(const vfs::Vfs& filesystem, const EnqueueLoadStep* enqueue) {
    auto loaded = data::ui::load_cursors(filesystem);
    if (!loaded) { problems_.push_back(core::format_diagnostic(loaded.error())); return; }
    if (enqueue == nullptr) {
        for (auto& [name, definition] : loaded.value()) prepare_pointer(filesystem, name, std::move(definition));
        return;
    }
    // The same pointers in the same (name) order, a few milliseconds of decoding per load step.
    struct Slice final {
        BattleCursor* self;
        const vfs::Vfs* filesystem;
        std::shared_ptr<data::ui::CursorCatalog> catalog;
        std::shared_ptr<data::ui::CursorCatalog::iterator> next;
        EnqueueLoadStep enqueue;
        bool operator()() const {
            const auto started = std::chrono::steady_clock::now();
            while (*next != catalog->end()) {
                auto at = *next;
                ++*next;
                self->prepare_pointer(*filesystem, at->first, std::move(at->second));
                if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() >= 6.0) break;
            }
            if (*next != catalog->end()) enqueue(*this);
            return true;
        }
    };
    auto catalog = std::make_shared<data::ui::CursorCatalog>(std::move(loaded.value()));
    auto next = std::make_shared<data::ui::CursorCatalog::iterator>(catalog->begin());
    (*enqueue)(Slice{this, &filesystem, std::move(catalog), std::move(next), *enqueue});
}

void BattleCursor::prepare_pointer(const vfs::Vfs& filesystem, const std::string& name, data::ui::CursorDefinition definition) {
    {
        Pointer pointer;
        pointer.definition = std::move(definition);
        for (const auto& path : pointer.definition.frames) {
            const auto texture = assets::load_texture(filesystem, path);
            std::string failure;
            Ref<Image> image;
            if (texture) image = texture_image(texture.value(), failure);
            else failure = core::format_diagnostic(texture.error());
            if (image.is_null() || image->get_width() > 256 || image->get_height() > 256
                || pointer.definition.hot_x >= static_cast<std::uint32_t>(image->get_width())
                || pointer.definition.hot_y >= static_cast<std::uint32_t>(image->get_height())) {
                problems_.push_back(name + ": unusable frame " + path + " " + failure);
                break;
            }
            pointer.images.push_back(image);
        }
        if (pointer.images.empty()) problems_.push_back(name + ": no usable frames");
        pointers_.emplace(name, std::move(pointer));
    }
}
void BattleCursor::set_scale(const double scale) {
    if (!std::isfinite(scale) || scale <= 0.0 || std::abs(scale - scale_) < 1e-3) return;
    scale_ = scale;
    installed_ = false; // the next update installs the frame at the new size
}
void BattleCursor::fit(const Vector2 size) {
    const auto* settings = ActiveSettings::get();
    const int level = settings != nullptr ? settings->gameplay.cursor_size : ui::cursor_size_default;
    set_scale(ui::cursor_scale(level, static_cast<std::uint32_t>(std::max(0.0F, size.x)),
        static_cast<std::uint32_t>(std::max(0.0F, size.y))));
}
void BattleCursor::rescale(Pointer& pointer) const {
    if (pointer.scaled_for == scale_ && pointer.scaled_images.size() == pointer.images.size()) return;
    pointer.scaled_images.clear(); pointer.scaled_textures.clear();
    // A hardware pointer is at most 256 pixels on a side; the scale stops there.
    int largest = 1;
    for (const auto& image : pointer.images) largest = std::max({largest, image->get_width(), image->get_height()});
    const double scale = ui::cursor_fit_scale(scale_, largest);
    for (std::size_t index = 0; index < pointer.images.size(); ++index) {
        if (scale == 1.0) {
            pointer.scaled_images.push_back(pointer.images[index]);
            continue;
        }
        Ref<Image> image = pointer.images[index]->duplicate();
        const auto pixels = ui::cursor_pixels(image->get_width(), image->get_height(), 0, 0, scale);
        image->resize(pixels.width, pixels.height, Image::INTERPOLATE_CUBIC);
        pointer.scaled_images.push_back(image);
    }
    const auto& first = pointer.images.front();
    const auto hot = ui::cursor_pixels(first->get_width(), first->get_height(),
        static_cast<int>(pointer.definition.hot_x), static_cast<int>(pointer.definition.hot_y), scale);
    pointer.scaled_hot = Vector2(static_cast<real_t>(hot.hot_x), static_cast<real_t>(hot.hot_y));
    pointer.scaled_for = scale_;
}
void BattleCursor::update(const std::string_view id, const double delta) { update_pointer(id, delta); }
void BattleCursor::update_menu(const std::string_view id, const double delta) {
    if (pointer_holder != this) installed_ = false; // another cursor held (or cleared) the OS pointer since this one's last frame
    if (pointer_holder != nullptr && pointer_holder != this) return; // a battle or the galaxy has it
    update_pointer(id, delta);
}
void BattleCursor::update_pointer(const std::string_view id, const double delta) {
    const bool changed = id_ != id;
    if (changed) { id_ = id; elapsed_ = 0.0; }
    else if (std::isfinite(delta)) elapsed_ += std::max(0.0, delta);
    auto found = pointers_.find(id_);
    if (found == pointers_.end() || found->second.images.empty()) found = pointers_.find("POINTER_NORMAL");
    if (found == pointers_.end() || found->second.images.empty()) {
        active_ = nullptr;
        frame_ = 0;
        if (installed_ || holds_pointer()) {
            if (auto* input = Input::get_singleton()) {
                if (holds_pointer()) { install(*input, Ref<Resource>{}, {}); pointer_holder = nullptr; }
                installed_ = false;
                ++system_restores_;
            }
        }
        if (capture_pointer_ != nullptr) capture_pointer_->hide();
        return;
    }
    auto& pointer = found->second;
    rescale(pointer);
    active_ = &pointer;
    const auto next = ui::cursor_frame(elapsed_, pointer.definition.frame_delay, pointer.images.size());
    if (changed || !installed_ || next != frame_) {
        frame_ = next;
        if (auto* input = Input::get_singleton()) {
            // CU-03, CU-13: the OS needs pixels for each shape. Passing a
            // texture makes Godot read those same pixels back from the GPU.
            install(*input, pointer.scaled_images[frame_], pointer.scaled_hot);
            pointer_holder = this;
            installed_ = true;
        }
    }
}
void BattleCursor::write_report(std::ostream& output) const {
    output << "{\"id\": \"" << id_ << "\", \"frame\": " << frame_
        << ", \"hardware\": " << (installed_ ? "true" : "false") << ", \"definitions\": " << pointers_.size();
    output << ", \"overlay_visible\": " << (capture_pointer_ != nullptr && capture_pointer_->is_visible() ? "true" : "false");
    output << ", \"system_restores\": " << system_restores_;
    if (active_ != nullptr) {
        const auto& pointer = *active_;
        output << ", \"art_id\": \"" << pointer.definition.name << '\"';
        output << ", \"frames\": " << pointer.images.size() << ", \"hotspot\": [" << pointer.definition.hot_x
            << ',' << pointer.definition.hot_y << "], \"delay\": " << pointer.definition.frame_delay
            << ", \"scale\": " << pointer.scaled_for;
    }
    output << ", \"problems\": " << problems_.size() << '}';
}
void BattleCursor::composite(const Ref<Image> image, const Vector2 point) const {
    if (image.is_null() || active_ == nullptr) return;
    const auto& pointer = *active_;
    const auto source = pointer.scaled_images[std::min(frame_, pointer.scaled_images.size() - 1)];
    image->blend_rect(source, Rect2i(0, 0, source->get_width(), source->get_height()),
        Vector2i(static_cast<int>(std::lround(point.x)) - static_cast<int>(pointer.scaled_hot.x),
                 static_cast<int>(std::lround(point.y)) - static_cast<int>(pointer.scaled_hot.y)));
}
void BattleCursor::capture_overlay(Node& host, const Vector2 point, const bool enabled) {
    if (!enabled || active_ == nullptr) {
        if (capture_pointer_ != nullptr) capture_pointer_->hide();
        return;
    }
    if (capture_layer_ == nullptr) {
        // CU-03: viewport screenshots exclude hardware cursors, so diagnostic runs draw
        // the exact same frame above the HUD. This control never receives input.
        capture_layer_ = memnew(CanvasLayer);
        capture_layer_->set_layer(100);
        host.add_child(capture_layer_);
        capture_layer_id_ = static_cast<std::int64_t>(capture_layer_->get_instance_id());
        capture_pointer_ = memnew(TextureRect);
        capture_pointer_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        capture_layer_->add_child(capture_pointer_);
    }
    auto& pointer = *active_;
    // Only the diagnostic overlay samples a GPU texture. Keep one per frame
    // until rescale invalidates the entire set, including the old hotspot.
    if (pointer.scaled_textures.empty()) pointer.scaled_textures.resize(pointer.scaled_images.size());
    auto& texture = pointer.scaled_textures[frame_];
    if (texture.is_null()) texture = ImageTexture::create_from_image(pointer.scaled_images[frame_]);
    capture_pointer_->show();
    capture_pointer_->set_texture(texture);
    capture_pointer_->set_position(point - pointer.scaled_hot);
    capture_pointer_->set_size(Vector2(static_cast<real_t>(pointer.scaled_images[frame_]->get_width()),
        static_cast<real_t>(pointer.scaled_images[frame_]->get_height())));
}
}
