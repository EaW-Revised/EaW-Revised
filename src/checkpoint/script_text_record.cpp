#include "eawr/checkpoint/script_text_record.hpp"

#include "eawr/checkpoint/name_record.hpp"
#include "encoding_internal.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <utility>

namespace eawr::checkpoint {
namespace {

template <class T>
core::Result<T> fail(std::string message) {
    return core::Result<T>::failure(detail::diagnostic(diagnostic_codes::section_invalid, "script text record: " + std::move(message)));
}

// The first rule the record breaks, or empty.
std::string_view broken_rule(const ScriptTextRecord& record) {
    const auto& rows = record.scripts;
    if (std::adjacent_find(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return !(a.path < b.path); }) != rows.end())
        return "scripts are not in ascending order";
    constexpr unsigned hosts = script_host_story | script_host_object;
    constexpr ScriptTextLimits limits;
    std::set<std::string_view> texts;
    std::size_t total{};
    for (const auto& row : rows) {
        if (row.path.empty() || row.hosts == 0 || (row.hosts & ~hosts) != 0) return "invalid script row";
        if (row.origin < ScriptTextOrigin::stored || row.origin > ScriptTextOrigin::compiled) return "unknown script origin";
        if ((row.origin == ScriptTextOrigin::stored) != static_cast<bool>(row.text)) return "a stored script without its text";
        if (!row.text) continue;
        if (row.text->starts_with('\x1b')) return "compiled code as a script text";
        if (row.text->size() > limits.script) return "a script text over the size limit";
        if (texts.insert(*row.text).second) total += row.text->size();
        if (total > limits.total) return "script texts over the size limit";
    }
    return {};
}

void text(detail::Writer& out, const std::string_view value) {
    out.u32(static_cast<std::uint32_t>(value.size()));
    out.raw(std::span(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}
std::string text(detail::Reader& in) {
    const auto bytes = in.take(in.u32());
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace

std::size_t apply_script_text_limits(ScriptTextRecord& record, const ScriptTextLimits& limits) {
    std::set<std::string_view> kept; // views of texts that stay in the record
    std::size_t total{}, left_out{};
    for (auto& row : record.scripts) {
        if (!row.text || kept.contains(*row.text)) continue;
        if (row.text->size() <= limits.script && row.text->size() <= limits.total - total) {
            total += row.text->size();
            kept.insert(*row.text);
            continue;
        }
        row.origin = ScriptTextOrigin::too_large; row.text.reset(); ++left_out;
    }
    return left_out;
}

core::Result<Section> encode_script_text_record(const ScriptTextRecord& record) {
    if (const auto rule = broken_rule(record); !rule.empty()) return fail<Section>(std::string(rule));
    // A text stands where the first script that has it is listed, so neighbours in a folder stay neighbours: the compression of
    // the save file finds more in common than in any order by content.
    std::map<std::string_view, std::uint32_t> texts;
    detail::Writer out;
    out.u32(static_cast<std::uint32_t>(record.scripts.size()));
    for (const auto& row : record.scripts) {
        out.u8(row.hosts); out.u8(static_cast<std::uint8_t>(row.origin)); out.raw(row.program); text(out, row.path);
        if (!row.text) continue;
        const auto [at, first] = texts.try_emplace(*row.text, static_cast<std::uint32_t>(texts.size()));
        out.u32(at->second);
        if (first) text(out, *row.text);
    }
    return core::Result<Section>::success(
        {static_cast<std::uint16_t>(SectionId::script_text_record), script_text_record_version, false, std::move(out.bytes())});
}

core::Result<std::optional<ScriptTextRecord>> inspect_script_text_record(const Checkpoint& saved) {
    using Out = std::optional<ScriptTextRecord>;
    const auto* section = saved.find(SectionId::script_text_record);
    if (!section) return core::Result<Out>::success(std::nullopt);
    if (section->version != script_text_record_version) return fail<Out>("unsupported version " + std::to_string(section->version));
    detail::Reader in(section->bytes);
    ScriptTextRecord record;
    const auto count = in.u32();
    // The remaining bytes must be able to hold the rows, so a damaged count never allocates.
    if (in.failed() || count > in.remaining() / 38) return fail<Out>("damaged script count");
    record.scripts.reserve(count);
    std::vector<std::shared_ptr<const std::string>> texts;
    for (std::uint32_t i = 0; i < count; ++i) {
        SavedScript row;
        row.hosts = in.u8(); row.origin = static_cast<ScriptTextOrigin>(in.u8()); row.program = in.digest(); row.path = text(in);
        if (row.origin == ScriptTextOrigin::stored) {
            const auto index = in.u32();
            if (index == texts.size()) texts.push_back(std::make_shared<const std::string>(text(in)));
            if (index >= texts.size()) return fail<Out>("damaged script text");
            row.text = texts[index];
        }
        if (in.failed()) return fail<Out>("damaged scripts");
        record.scripts.push_back(std::move(row));
    }
    if (in.remaining() != 0) return fail<Out>("trailing bytes");
    if (const auto rule = broken_rule(record); !rule.empty()) return fail<Out>(std::string(rule));
    return core::Result<Out>::success(std::move(record));
}

} // namespace eawr::checkpoint
