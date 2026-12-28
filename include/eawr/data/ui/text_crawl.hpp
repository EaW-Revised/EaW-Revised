#pragma once

// The 3D text crawls that movies draw over their picture (`Text_Crawl_Name` in movies.xml, rules TCR-01 to TCR-03 in
// docs/behaviour/text-crawl.md). A crawl is one `TextScroll` of StarWars3DTextCrawl.xml: a model with a camera bone, the
// texts drawn onto its `text` and `header` meshes, and the frames of its fades. Engine-free.

#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data::ui {

namespace diagnostic_codes {
inline constexpr std::string_view text_crawl_catalog = "EAWR-UI-0710"; // StarWars3DTextCrawl.xml missing or malformed
inline constexpr std::string_view text_crawl_unknown = "EAWR-UI-0711"; // name not declared, or without any specification
inline constexpr std::string_view text_crawl_unusable = "EAWR-UI-0712"; // declared, but its model or texts cannot be drawn
} // namespace diagnostic_codes

inline constexpr std::string_view text_crawls_xml_path = "data/xml/starwars3dtextcrawl.xml";

// One text of a crawl and the texture it is drawn into. The member defaults are the original's (TCR-02).
struct TextCrawlText final {
    std::vector<std::string> ids; // text keys, in order
    std::string font{"Arial Bold"};
    std::int32_t size{100}; // height of the font's line cell in texture pixels
    float stretch{1.0F};    // scales the height and keeps the width of the letters
    std::int32_t padding{}; // extra pixels after each character
    std::int32_t texture_width{512};
    std::int32_t texture_height{128};
};

struct TextCrawlDefinition final {
    std::string name;
    std::string model{"W_TextScroll.alo"};
    std::string shader{"MeshAlpha"}; // only meshes with this shader take the texts
    std::string texture_parameter{"BaseTexture"};
    std::string camera_bone{"camera"};
    std::int32_t fade_in_start{}, fade_in_end{};
    std::int32_t fade_out_start{}, fade_out_end{};
    bool has_header{true};
    TextCrawlText text, header;
};

// The crawl `name` (ASCII case-insensitive; the first declaration wins) for `language` (a text language word such as
// "english"): the values of the language's `Data_Specifications` over the English ones, or the English ones alone.
[[nodiscard]] core::Result<TextCrawlDefinition> resolve_text_crawl(
    const vfs::Vfs& filesystem, std::string_view name, std::string_view language);

} // namespace eawr::data::ui
