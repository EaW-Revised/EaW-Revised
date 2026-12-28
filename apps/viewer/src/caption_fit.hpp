#pragma once

namespace eawr::viewer {

// A one-line caption in an authored rectangle: the largest size not above `size` whose text is at most `width` wide and
// whose line, `line_height` tall at `size` and scaling with it, is at most `height` tall. Never below 1.
template <class WidthAt>
[[nodiscard]] int fitted_caption_size(const int size, const float line_height, const float width, const float height,
                                      const WidthAt& width_at) {
    int fitted = size;
    while (fitted > 1
        && !(width_at(fitted) <= width && line_height * static_cast<float>(fitted) / static_cast<float>(size) <= height))
        --fitted;
    return fitted;
}

// #7382: a caption that wraps past the bottom of its rectangle, and so onto the row below. A rectangle authored for
// several lines holds them and is left alone.
[[nodiscard]] constexpr bool caption_leaves_row(const int lines, const float line_height, const float height) {
    return lines > 1 && line_height * static_cast<float>(lines) > height;
}

} // namespace eawr::viewer
