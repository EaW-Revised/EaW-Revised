#include "report.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/data/ui/text_database.hpp"
#include <algorithm>
namespace eawr::loadcheck {
namespace {
// At most `limit` bytes, cut before a UTF-8 character.
std::string shortened(const std::string& text, const std::size_t limit) {
    auto end = std::min(text.size(), limit);
    while (end < text.size() && end && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) --end;
    return text.substr(0, end);
}
// Source ids are "<layer id>:<archive or loose file>"; a layer id can hold a colon itself ("workshop:123").
std::string layer_of(const core::Diagnostic& diagnostic, const std::span<const std::string> layers) {
    if (!diagnostic.source_id) return {};
    for (const auto& layer : layers)
        if (diagnostic.source_id->size() > layer.size() && diagnostic.source_id->starts_with(layer)
            && (*diagnostic.source_id)[layer.size()] == ':') return layer;
    return {};
}
std::string sources_json(const Group& group) {
    std::map<std::string, std::size_t> layers;
    std::vector<std::pair<std::pair<std::string, std::string>, std::size_t>> files(group.sources.begin(), group.sources.end());
    for (const auto& [source, count] : files) layers[source.first] += count;
    std::stable_sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string out = ",\"layers\":[";
    for (const auto& [layer, count] : layers) {
        if (out.back() != '[') out += ',';
        out += "{\"layer\":" + core::json_quote(layer) + ",\"count\":" + std::to_string(count) + '}';
    }
    out += "],\"file_count\":" + std::to_string(files.size()) + ",\"files\":[";
    for (std::size_t i = 0; i < std::min(files.size(), max_group_sources); ++i) {
        const auto& [source, count] = files[i];
        if (i) out += ',';
        out += "{\"layer\":" + core::json_quote(source.first) + ",\"file\":" + core::json_quote(shortened(source.second, 256))
            + ",\"count\":" + std::to_string(count) + '}';
    }
    return out + ']';
}
}
void add(Groups& groups, std::string code, std::string example, core::Severity severity) {
    auto& group = groups[std::move(code)];
    ++group.count;
    group.severity = std::max(group.severity, severity);
    if (group.examples.size() < 3) group.examples.push_back(std::move(example));
}
void add(Groups& groups, const core::Diagnostic& diagnostic, const std::span<const std::string> layers) {
    auto example = diagnostic.message;
    if (diagnostic.logical_path && !diagnostic.logical_path->empty()) {
        example += " (file " + *diagnostic.logical_path;
        if (diagnostic.line) {
            example += ':' + std::to_string(*diagnostic.line);
            if (diagnostic.column) example += ':' + std::to_string(*diagnostic.column);
        }
        example += ')';
        ++groups[diagnostic.code].sources[{layer_of(diagnostic, layers), *diagnostic.logical_path}];
    }
    add(groups, diagnostic.code, std::move(example), diagnostic.severity);
}
void add_text_lists(Groups& groups, const std::span<const core::Diagnostic> diagnostics) {
    for (const auto& d : diagnostics)
        if (d.code == data::ui::diagnostic_codes::text_list_line || d.code == data::ui::diagnostic_codes::text_list_replaced)
            add(groups, d.code, d.logical_path.value_or("") + ": " + d.message, d.severity);
}
std::size_t count(const Groups& groups, core::Severity severity) {
    std::size_t total{};
    for (const auto& [code, group] : groups) if (group.severity == severity) total += group.count;
    return total;
}
std::string groups_json(const Groups& groups) {
    std::string out = "[";
    for (const auto& [code, group] : groups) {
        if (out.size() > 1) out += ',';
        out += "{\"code\":" + core::json_quote(code) + ",\"severity\":" + core::json_quote(core::to_string(group.severity))
            + ",\"count\":" + std::to_string(group.count) + ",\"examples\":[";
        for (std::size_t i = 0; i < group.examples.size(); ++i) {
            if (i) out += ',';
            out += core::json_quote(shortened(group.examples[i], 2048));
        }
        out += ']';
        if (!group.sources.empty()) out += sources_json(group);
        out += '}';
    }
    return out + ']';
}
std::string content_code(sim::MatchIdentity identity) {
    std::erase_if(identity.domains, [](const auto& d) { return d.name == "map-path" || d.name == "map-digest"; });
    identity = sim::compute_match_identity(std::move(identity));
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    std::string code;
    for (unsigned i = 0; i < 10; ++i) {
        unsigned value = 0;
        for (unsigned bit = i * 5; bit < i * 5 + 5; ++bit)
            value = (value << 1U) | ((identity.sha256[bit / 8] >> (7U - bit % 8)) & 1U);
        code += alphabet[value];
    }
    return code;
}
}
