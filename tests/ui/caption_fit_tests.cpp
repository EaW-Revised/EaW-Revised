// The options pages' one-line captions (#7382): how far a caption shrinks to stay in its authored rectangle.
#include "../../apps/viewer/src/caption_fit.hpp"
#include "ui_test_support.hpp"

#include <limits>

int main() {
    using eawr::test::ui::expect;
    using eawr::viewer::caption_leaves_row;
    using eawr::viewer::fitted_caption_size;
    const auto width_at = [](const int size) { return static_cast<float>(size) * 10.0F; };
    const float unbounded = std::numeric_limits<float>::infinity();
    expect(fitted_caption_size(14, 16.0F, 140.0F, 16.0F, width_at) == 14, "a caption that fits keeps its size");
    expect(fitted_caption_size(14, 16.0F, 125.0F, 16.0F, width_at) == 12, "a wide one shrinks to the width");
    expect(fitted_caption_size(14, 28.0F, 140.0F, 16.0F, width_at) == 8, "a tall one shrinks to the height");
    expect(fitted_caption_size(14, 28.0F, 125.0F, unbounded, width_at) == 12, "without a height bound only the width counts");
    expect(fitted_caption_size(14, 28.0F, 0.0F, 0.0F, width_at) == 1, "the search ends");
    expect(!caption_leaves_row(1, 20.0F, 16.0F), "one line is never re-fitted");
    expect(caption_leaves_row(2, 16.0F, 20.0F), "a second line below a one-line row leaves it");
    expect(!caption_leaves_row(2, 16.0F, 40.0F), "a rectangle authored for two lines keeps them");
    return eawr::test::ui::failures() ? 1 : 0;
}
