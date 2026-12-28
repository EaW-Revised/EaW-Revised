#pragma once
// Asks the engine again for the picture of the window or of a SubViewport the player sees (picture_retry.hpp,
// shown_pictures.hpp).

#include "picture_marks.hpp"
#include "picture_retry.hpp"
#include "render_profile_viewport.hpp"
#include "shown_pictures.hpp"

#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace eawr::presentation::godot_backend {

namespace picture_retry_detail {

struct Watched final {
    PictureRetry retry;
    std::uint64_t target{}; // the render target's id, asked for once and only when some picture is lost
    std::uint64_t texture{};
    std::uint64_t entry{}; // ShownPicture::entry
};

[[nodiscard]] inline std::unordered_map<std::uint64_t, Watched>& watched() {
    static std::unordered_map<std::uint64_t, Watched> value;
    return value;
}

// On the render thread: whether the engine has a picture behind this viewport texture.
inline void look(const godot::RID texture) {
    auto* rendering = godot::RenderingServer::get_singleton();
    auto* device = rendering ? rendering->get_rendering_device() : nullptr;
    if (device == nullptr) return;
    lost_pictures().set(static_cast<std::uint64_t>(texture.get_id()),
        !device->texture_is_valid(rendering->texture_get_rd_texture(texture)));
}

// On the render thread, after the last frame of a freed view: its marks go with it, or every later frame would look.
inline void forget(const std::int64_t target, const std::int64_t texture) {
    for (const std::int64_t id : {target, texture}) {
        lost_pictures().set(static_cast<std::uint64_t>(id), false);
        undecoded_pictures().set(static_cast<std::uint64_t>(id), false);
    }
}

inline void watch(godot::Viewport& viewport, const std::uint64_t entry, const bool shown, const bool kept,
                  const std::uint64_t now_ms) {
    auto& rendering = *godot::RenderingServer::get_singleton();
    Watched& item = watched()[static_cast<std::uint64_t>(viewport.get_instance_id())];
    if (item.entry != entry) item = {.retry = {}, .target = 0, .texture = 0, .entry = entry};
    if (!shown) {
        static_cast<void>(item.retry.observe({}, false, false, now_ms));
        return;
    }
    const godot::RID texture = viewport.get_texture()->get_rid();
    item.texture = static_cast<std::uint64_t>(texture.get_id());
    const godot::Vector2 extent = viewport.get_texture()->get_size();
    const PictureRetry::Size size{static_cast<std::uint32_t>(std::max(0.0F, extent.x)),
        static_cast<std::uint32_t>(std::max(0.0F, extent.y))};
    auto& lost = lost_pictures();
    bool missing = false;
    if (lost.any()) {
        if (item.target == 0) {
            item.target = static_cast<std::uint64_t>(rendering.viewport_get_render_target(viewport.get_viewport_rid()).get_id());
        }
        missing = lost.contains(item.target) || lost.contains(item.texture);
    }
    switch (item.retry.observe(size, true, missing, now_ms)) {
    case PictureRetry::Step::none: break;
    case PictureRetry::Step::check:
        rendering.call_on_render_thread(callable_mp_static(&look).bind(texture));
        break;
    case PictureRetry::Step::ask:
        if (item.retry.requests() == 1) {
            godot::UtilityFunctions::print("EAWR picture: the engine has none at ", extent, "; asking for it again");
        }
        // Only a new size makes the buffers. Both calls run before the next frame is drawn, so the zero size is never
        // seen. A scene that is no longer drawn reports nothing any more: its old mark goes with the request.
        lost.set(item.target, false);
        // The new picture is empty: a view that is drawn once and kept has to draw it again.
        if (kept) undecoded_pictures().set(item.target, true);
        rendering.viewport_set_size(viewport.get_viewport_rid(), 0, 0);
        rendering.viewport_set_size(viewport.get_viewport_rid(), static_cast<std::int32_t>(size.width),
            static_cast<std::int32_t>(size.height));
        rendering.call_on_render_thread(callable_mp_static(&look).bind(texture));
        break;
    case PictureRetry::Step::back:
        godot::UtilityFunctions::print("EAWR picture: back after ", static_cast<int64_t>(item.retry.requests()), " request(s)");
        break;
    case PictureRetry::Step::gave_up:
        godot::UtilityFunctions::push_warning("EAWR picture: still missing after ",
            static_cast<int64_t>(item.retry.requests()), " requests; the next size change starts over");
        break;
    }
}

} // namespace picture_retry_detail

// Once per frame on the main thread, after the window's size is settled for this frame.
inline void retry_lost_pictures() {
    const auto* time = godot::Time::get_singleton();
    auto* rendering = godot::RenderingServer::get_singleton();
    auto* root = render_root();
    if (time == nullptr || rendering == nullptr || root == nullptr || !root->is_inside_tree()
        || rendering->get_rendering_device() == nullptr) return;
    const std::uint64_t now_ms = time->get_ticks_msec();
    auto& list = shown_pictures();
    std::erase_if(list, [](const ShownPicture& row) { return godot::ObjectDB::get_instance(row.viewport) == nullptr; });
    const bool minimised = root->get_mode() == godot::Window::MODE_MINIMIZED;
    picture_retry_detail::watch(*root, 0, seen(minimised, true, true), false, now_ms);
    for (const ShownPicture& row : list) {
        if (auto* viewport = godot::Object::cast_to<godot::Viewport>(godot::ObjectDB::get_instance(row.viewport))) {
            picture_retry_detail::watch(*viewport, row.entry, on_screen(row, minimised), row.kept, now_ms);
        }
    }
    auto& watched = picture_retry_detail::watched();
    if (watched.size() > list.size() + 1) {
        const auto root_id = static_cast<std::uint64_t>(root->get_instance_id());
        std::erase_if(watched, [&](const auto& entry) {
            if (entry.first == root_id || std::any_of(list.begin(), list.end(),
                    [&](const ShownPicture& row) { return row.viewport == entry.first; })) return false;
            rendering->call_on_render_thread(callable_mp_static(&picture_retry_detail::forget)
                .bind(static_cast<std::int64_t>(entry.second.target), static_cast<std::int64_t>(entry.second.texture)));
            return true;
        });
    }
}

} // namespace eawr::presentation::godot_backend
