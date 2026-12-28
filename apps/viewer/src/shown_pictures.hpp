#pragma once
// The SubViewports whose picture the player sees, and what decides whether it is on the screen at the moment. Not the list
// of the render profile: the view that shows the whole galaxy and the galaxy's backdrop take no antialiasing, but their
// pictures can get lost all the same (picture_retry_viewport.hpp). Main thread only. A freed view drops out by itself.

#include "picture_retry.hpp"

#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/core/object.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace eawr::presentation::godot_backend {

struct ShownPicture final {
    std::uint64_t viewport{};
    std::uint64_t owner{};  // the canvas item that shows it
    std::uint64_t driver{}; // the view whose drawing is switched off with it
    bool kept{};            // drawn only when something changes, so a new picture has to be drawn again
    std::uint64_t entry{};  // a new number for every show_picture: a view shown anew starts with a fresh timer
};

[[nodiscard]] inline std::vector<ShownPicture>& shown_pictures() {
    static std::vector<ShownPicture> value;
    return value;
}

// `driver` is the view itself, or the one that shows it. A kept view is switched off while its picture is good, so its own
// update mode says nothing about the screen.
inline void show_picture(const godot::SubViewport& viewport, const godot::CanvasItem& owner,
                         const godot::SubViewport& driver, const bool kept = false) {
    const auto id = static_cast<std::uint64_t>(viewport.get_instance_id());
    auto& list = shown_pictures();
    static std::uint64_t entries{};
    std::erase_if(list, [id](const ShownPicture& row) { return row.viewport == id; });
    list.push_back({id, static_cast<std::uint64_t>(owner.get_instance_id()),
        static_cast<std::uint64_t>(driver.get_instance_id()), kept, ++entries});
}

[[nodiscard]] inline bool on_screen(const ShownPicture& picture, const bool window_minimised) {
    const auto* owner = godot::Object::cast_to<godot::CanvasItem>(godot::ObjectDB::get_instance(picture.owner));
    const auto* driver = godot::Object::cast_to<godot::SubViewport>(godot::ObjectDB::get_instance(picture.driver));
    return owner != nullptr && driver != nullptr && seen(window_minimised, owner->is_visible_in_tree(),
        driver->get_update_mode() != godot::SubViewport::UPDATE_DISABLED);
}

} // namespace eawr::presentation::godot_backend
