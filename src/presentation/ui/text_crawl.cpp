#include "eawr/presentation/ui/text_crawl.hpp"

#include <algorithm>
#include <bit>
#include <utility>

namespace eawr::presentation::ui {
namespace {

// Splits at line feeds and at the two characters `\n`. A text that ends with one has no empty last line.
std::vector<std::u16string> split_lines(const std::u16string& text) {
    std::vector<std::u16string> out;
    std::u16string line;
    for (std::size_t at = 0; at < text.size(); ++at) {
        const bool escaped = text[at] == u'\\' && at + 1 < text.size() && text[at + 1] == u'n';
        if (!escaped && text[at] != u'\n') { line += text[at]; continue; }
        out.push_back(std::exchange(line, {}));
        if (escaped) ++at;
    }
    if (!line.empty()) out.push_back(std::move(line));
    return out;
}

} // namespace

std::optional<std::int32_t> text_crawl_frame(
    const data::ui::MovieDefinition& movie, const std::uint32_t picture, const std::int32_t frames) noexcept {
    // The original asks the decoder, which already stands on the next picture.
    const auto now = static_cast<std::int64_t>(picture) + 1;
    const auto frame = now - movie.text_crawl_start;
    if (picture == 0 || frame < 0 || frame >= frames) return std::nullopt;
    if (movie.text_crawl_end >= 0 && now > movie.text_crawl_end) return std::nullopt;
    return static_cast<std::int32_t>(frame);
}

float text_crawl_opacity(const data::ui::TextCrawlDefinition& crawl, const std::int32_t frame, const std::int32_t frames) noexcept {
    const auto in = std::min(crawl.fade_in_start, frames);
    if (in != crawl.fade_in_end && in <= frame && frame <= crawl.fade_in_end)
        return static_cast<float>(frame - in) / static_cast<float>(crawl.fade_in_end - in);
    const auto out = std::min(crawl.fade_out_start, frames);
    const auto gone = out < crawl.fade_out_end ? std::min(crawl.fade_out_end, frames) : frames;
    if (out < gone && out <= frame)
        return std::clamp(1.0F - static_cast<float>(frame - out + 1) / static_cast<float>(gone - out), 0.0F, 1.0F);
    return 1.0F;
}

std::int32_t text_crawl_width(const TextCrawlLine& line, const std::int32_t padding, CharacterWidths& widths) {
    std::int32_t out{};
    for (const char16_t ch : line.text) out += widths.width(ch) + padding + (ch == u' ' ? line.space : 0);
    return out;
}

std::vector<TextCrawlLine> text_crawl_lines(const std::vector<std::u16string>& paragraphs,
    const data::ui::TextCrawlText& style, const bool justify, CharacterWidths& widths) {
    std::u16string all;
    for (const auto& paragraph : paragraphs) all += paragraph + u"\n \n \n";
    std::vector<TextCrawlLine> out;
    const auto fits = [&](const std::u16string& text) {
        // width / texture_width <= 0.9, in integers
        return std::int64_t{10} * text_crawl_width({text, 0}, style.padding, widths) <= std::int64_t{9} * style.texture_width;
    };
    for (auto& line : split_lines(all)) {
        while (!fits(line)) {
            auto head = line;
            std::size_t skip = 1; // the space at the break
            while (!fits(head)) {
                if (const auto space = head.rfind(u' '); space != std::u16string::npos) { head.resize(space); continue; }
                // One word wider than the texture breaks between characters.
                while (head.size() > 1 && !fits(head)) head.pop_back();
                skip = 0;
                break;
            }
            line.erase(0, head.size() + skip);
            if (!head.empty()) out.push_back({std::move(head), 0});
        }
        if (!line.empty()) out.push_back({std::move(line), 0}); // an empty line takes no room
    }
    if (justify) for (auto& line : out) {
        const auto last = line.text.find_last_not_of(u' ');
        if (last == std::u16string::npos || std::u16string_view(u"!.?").find(line.text[last]) != std::u16string_view::npos) continue;
        const auto spaces = static_cast<std::int32_t>(std::count(line.text.begin(), line.text.end(), u' '));
        auto drawn = text_crawl_width(line, style.padding, widths);
        drawn += drawn & 1;
        if (spaces != 0 && drawn < style.texture_width) line.space = (style.texture_width - drawn) / spaces;
    }
    return out;
}

std::int32_t text_crawl_pitch(const std::int32_t cell) noexcept {
    // The smallest power of two above the height: 64 for 52 pixels, but 128 for 64.
    return cell <= 0 ? 1 : std::int32_t{1} << std::min(std::bit_width(static_cast<std::uint32_t>(cell)), 14);
}

} // namespace eawr::presentation::ui
