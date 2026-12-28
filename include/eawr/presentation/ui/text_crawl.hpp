#pragma once

// When a movie's 3D text crawl shows, how strong, and how its text is broken into lines (docs/behaviour/text-crawl.md,
// TCR-04 to TCR-08). The viewer draws it (apps/viewer/src/text_crawl.hpp). Engine-free.

#include "eawr/data/ui/movie.hpp"
#include "eawr/data/ui/text_crawl.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::ui {

// TCR-06: the original's crawl camera: this horizontal field of view (radians) at this width to height, near and far plane.
// The picture is stretched over the movie's rectangle whatever its shape.
inline constexpr float text_crawl_horizontal_fov = 1.0F;
inline constexpr float text_crawl_aspect = 4.0F / 3.0F;
inline constexpr float text_crawl_near = 1.0F, text_crawl_far = 1000.0F;

// TCR-04: the frame of the crawl's animation while the movie shows its picture number `picture` (from 1), or none while no
// crawl shows. `frames` is the length of the animation.
[[nodiscard]] std::optional<std::int32_t> text_crawl_frame(
    const data::ui::MovieDefinition& movie, std::uint32_t picture, std::int32_t frames) noexcept;

// TCR-05: the opacity of the texts at that frame, 0 to 1.
[[nodiscard]] float text_crawl_opacity(const data::ui::TextCrawlDefinition& crawl, std::int32_t frame, std::int32_t frames) noexcept;

// One line of a crawl texture: its characters, and the pixels a justified line adds to each space.
struct TextCrawlLine final {
    std::u16string text;
    std::int32_t space{};
    friend bool operator==(const TextCrawlLine&, const TextCrawlLine&) = default;
};

// The advance of each character of a font in pixels. Not const: a font may read a letter when it is first asked for.
class CharacterWidths {
public:
    [[nodiscard]] virtual std::int32_t width(char16_t character) = 0;
protected:
    ~CharacterWidths() = default;
};

// The width of a line as drawn: characters, padding and the added space.
[[nodiscard]] std::int32_t text_crawl_width(const TextCrawlLine& line, std::int32_t padding, CharacterWidths& widths);

// TCR-07: the paragraphs, each followed by two blank lines, broken into lines of at most nine tenths of the texture's width.
// With `justify` every line fills the whole width except one that ends a sentence.
[[nodiscard]] std::vector<TextCrawlLine> text_crawl_lines(const std::vector<std::u16string>& paragraphs,
    const data::ui::TextCrawlText& style, bool justify, CharacterWidths& widths);

// TCR-08: the distance between two lines, for a font whose line cell is `cell` pixels high.
[[nodiscard]] std::int32_t text_crawl_pitch(std::int32_t cell) noexcept;

} // namespace eawr::presentation::ui
