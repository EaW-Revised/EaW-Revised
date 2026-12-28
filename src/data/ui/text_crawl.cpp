#include "eawr/data/ui/text_crawl.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/vfs/vfs.hpp"

#include "ui_internal.hpp"
// Relative: the viewer build compiles this file without src/data on its path.
#include "../xml_internal.hpp"

#include <algorithm>
#include <utility>

namespace eawr::data::ui {
namespace {

using Result = core::Result<TextCrawlDefinition>;

// A crawl texture is one image of this many pixels a side at most, whatever the data asks for.
constexpr std::int32_t largest_texture = 8192;

Result failure(const std::string_view code, std::string message, std::optional<std::string> source = {}) {
    return Result::failure(core::Diagnostic{std::string(code), core::Severity::error, std::move(message),
        std::string(text_crawls_xml_path), {}, {}, std::move(source)});
}

std::string attribute(const pugi::xml_node node, const std::string_view name) {
    for (const pugi::xml_attribute entry : node.attributes())
        if (detail::iequals(entry.name(), name)) return core::trim(std::string_view(entry.value()), core::xml_whitespace);
    return {};
}

std::vector<std::string> words(const std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    for (const char ch : text) {
        if (ch != ',' && core::xml_whitespace.find(ch) == std::string_view::npos) { word += ch; continue; }
        if (!word.empty()) out.push_back(std::exchange(word, {}));
    }
    if (!word.empty()) out.push_back(std::move(word));
    return out;
}

void whole(std::int32_t& out, const std::string& value) {
    if (const auto number = retail::integer_value(value)) out = number->value;
}

void read_text(TextCrawlText& text, const std::string_view tag, const std::string& value) {
    const auto side = [&](std::int32_t& out) { whole(out, value); out = std::clamp(out, 1, largest_texture); };
    if (detail::iequals(tag, "Text_IDs")) text.ids = words(value);
    else if (detail::iequals(tag, "Font_Name")) text.font = value;
    else if (detail::iequals(tag, "Font_Size")) whole(text.size, value);
    else if (detail::iequals(tag, "Font_Character_Padding")) whole(text.padding, value);
    else if (detail::iequals(tag, "Texture_Width_Pow_2")) side(text.texture_width);
    else if (detail::iequals(tag, "Texture_Height_Pow_2")) side(text.texture_height);
    else if (detail::iequals(tag, "Font_Stretch_Factor")) {
        if (const auto number = retail::float_value(value))
            text.stretch = static_cast<float>(static_cast<double>(number->value.raw()) / sim::math::Fixed::scale);
    }
}

// Lays one `Data_Specifications` block over `out`; an empty value or `TBD` changes nothing.
void read_specification(TextCrawlDefinition& out, const pugi::xml_node block) {
    constexpr std::string_view header = "Header_";
    for (const pugi::xml_node node : block.children()) {
        if (node.type() != pugi::node_element) continue;
        const std::string_view tag = node.name();
        const std::string value = core::trim(std::string_view(node.child_value()), core::xml_whitespace);
        if (retail::is_placeholder(value)) continue;
        if (detail::iequals(tag, "Model_Name")) out.model = value;
        else if (detail::iequals(tag, "Polygon_Shader_Name")) out.shader = value;
        else if (detail::iequals(tag, "Polygon_Tex_Param_Name")) out.texture_parameter = value;
        else if (detail::iequals(tag, "Model_Camera_Bone_Name")) out.camera_bone = value;
        else if (detail::iequals(tag, "Fadein_Start_Frame")) whole(out.fade_in_start, value);
        else if (detail::iequals(tag, "Fadein_End_Frame")) whole(out.fade_in_end, value);
        else if (detail::iequals(tag, "Fadeout_Start_Frame")) whole(out.fade_out_start, value);
        else if (detail::iequals(tag, "Fadeout_End_Frame")) whole(out.fade_out_end, value);
        else if (detail::iequals(tag, "Has_Header")) out.has_header = retail::boolean(value).value_or(out.has_header);
        else if (tag.size() > header.size() && detail::iequals(tag.substr(0, header.size()), header))
            read_text(out.header, tag.substr(header.size()), value);
        else read_text(out.text, tag, value);
    }
}

} // namespace

Result resolve_text_crawl(const vfs::Vfs& filesystem, const std::string_view name, const std::string_view language) {
    const std::string path(text_crawls_xml_path);
    const auto record = filesystem.stat(path);
    const auto bytes = filesystem.open(path);
    if (!record || !bytes) return failure(diagnostic_codes::text_crawl_catalog, "StarWars3DTextCrawl.xml is missing");
    auto parsed = parse_document(bytes.value(), record.value());
    if (!parsed) {
        core::Diagnostic error = parsed.error();
        error.code = std::string(diagnostic_codes::text_crawl_catalog);
        return Result::failure(std::move(error));
    }
    for (const pugi::xml_node crawl : parsed.value().root.children()) {
        if (crawl.type() != pugi::node_element || !detail::iequals(attribute(crawl, "name"), name)) continue;
        // The last block of a language replaces an earlier one.
        pugi::xml_node english, own;
        for (const pugi::xml_node block : crawl.children()) {
            if (block.type() != pugi::node_element || !detail::iequals(block.name(), "Data_Specifications")) continue;
            const auto spoken = attribute(block, "language");
            if (detail::iequals(spoken, "english")) english = block;
            else if (detail::iequals(spoken, language)) own = block;
        }
        if (!english && !own) break;
        TextCrawlDefinition out;
        out.name = std::string(name);
        if (english) read_specification(out, english);
        if (own) read_specification(out, own);
        return Result::success(std::move(out));
    }
    return failure(diagnostic_codes::text_crawl_unknown, "text crawl \"" + std::string(name) + "\" is not declared",
        record.value().source_id);
}

} // namespace eawr::data::ui
