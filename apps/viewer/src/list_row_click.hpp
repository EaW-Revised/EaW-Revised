#pragma once

#include <algorithm>

namespace eawr::presentation::godot_backend {

// Clicking a row of a scrolled list in a scripted walk (#11012). Godot's ItemList::get_item_rect is in content space: it does not move
// with the scroll bar, so a click at the bare rectangle of a row below the fold lands on another row, or outside the list.

// The scroll that puts a row in the middle of the list; the scroll bar itself limits it at the end of the list.
[[nodiscard]] constexpr float list_row_scroll(const float row_top, const float row_height, const float list_height) noexcept {
    return std::max(0.0F, row_top + (row_height - list_height) * 0.5F);
}

// The height of a row's middle inside the list, at the scroll bar's actual value.
[[nodiscard]] constexpr float list_row_click_y(const float row_top, const float row_height, const float scroll) noexcept {
    return row_top + row_height * 0.5F - scroll;
}

} // namespace eawr::presentation::godot_backend
