#include "eawr/checkpoint/name_record.hpp"

#include "encoding_internal.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <string_view>
#include <tuple>
#include <utility>

namespace eawr::checkpoint {
namespace {

template <class T>
core::Result<T> fail(std::string message) {
    return core::Result<T>::failure(detail::diagnostic(diagnostic_codes::section_invalid, "name record: " + std::move(message)));
}

template <class Rows, class Key>
bool ascending(const Rows& rows, const Key key) {
    return std::adjacent_find(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return !(key(a) < key(b)); }) == rows.end();
}

auto ability_key(const NamedAbility& row) { return std::tie(row.type, row.kind, row.number); }

// The first rule the record breaks, or empty.
std::string_view broken_rule(const NameRecord& record) {
    const auto id = [](const auto& row) { return row.id; };
    if (!ascending(record.types, [](const auto& row) { return row.type; })) return "types are not in ascending order";
    if (!ascending(record.planets, id)) return "planets are not in ascending order";
    if (!ascending(record.routes, id)) return "routes are not in ascending order";
    if (!ascending(record.factions, [](const auto& row) { return row.player; })) return "factions are not in ascending order";
    if (!ascending(record.abilities, ability_key)) return "abilities are not in ascending order";
    if (!ascending(record.scripts, [](const auto& row) -> const std::string& { return row.path; })) return "scripts are not in ascending order";
    for (const auto& row : record.types)
        if (row.type == 0 || row.name.empty() || row.use < NamedTypeUse::placed || row.use > NamedTypeUse::unused) return "invalid type row";
    for (const auto* rows : {&record.planets, &record.routes})
        for (const auto& row : *rows) if (row.id == 0 || row.name.empty()) return "invalid planet or route row";
    for (const auto& row : record.factions) if (row.player == 0 || row.name.empty()) return "invalid faction row";
    for (const auto& row : record.abilities)
        if (row.type.empty() || row.kind < campaign::NumberedAbilityKind::control || row.kind > campaign::NumberedAbilityKind::spy)
            return "invalid ability row";
    constexpr unsigned hosts = script_host_ai | script_host_story | script_host_object;
    for (const auto& row : record.scripts) if (row.path.empty() || row.hosts == 0 || (row.hosts & ~hosts) != 0) return "invalid script row";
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

// Reads a row count and refuses one the remaining bytes cannot hold, so a damaged count never allocates.
template <class Row, class Read>
bool read_rows(detail::Reader& in, std::vector<Row>& rows, const std::size_t smallest, const Read read) {
    const auto count = in.u32();
    if (in.failed() || count > in.remaining() / smallest) return false;
    rows.reserve(count);
    for (std::uint32_t i = 0; i < count && !in.failed(); ++i) rows.push_back(read());
    return !in.failed();
}

} // namespace

core::Result<Section> encode_name_record(const NameRecord& record) {
    if (const auto rule = broken_rule(record); !rule.empty()) return fail<Section>(std::string(rule));
    std::map<std::string_view, std::uint32_t> classes; // few distinct names for many types
    for (const auto& row : record.types) classes.emplace(row.object_class, 0);
    std::uint32_t next{};
    detail::Writer out;
    out.u32(static_cast<std::uint32_t>(classes.size()));
    for (auto& [name, index] : classes) { index = next++; text(out, name); }
    out.u32(static_cast<std::uint32_t>(record.types.size()));
    for (const auto& row : record.types) {
        out.u64(row.type); out.u8(static_cast<std::uint8_t>(row.use)); out.u32(classes.at(row.object_class));
        out.raw(row.fingerprint); text(out, row.name);
    }
    for (const auto* rows : {&record.planets, &record.routes}) {
        out.u32(static_cast<std::uint32_t>(rows->size()));
        for (const auto& row : *rows) { out.u64(row.id); text(out, row.name); }
    }
    out.u32(static_cast<std::uint32_t>(record.factions.size()));
    for (const auto& row : record.factions) { out.u32(row.player); out.u32(row.faction); text(out, row.name); }
    out.u32(static_cast<std::uint32_t>(record.abilities.size()));
    for (const auto& row : record.abilities) {
        out.u8(static_cast<std::uint8_t>(row.kind)); out.u64(row.number); text(out, row.type); text(out, row.name);
    }
    out.u32(static_cast<std::uint32_t>(record.scripts.size()));
    for (const auto& row : record.scripts) { out.u8(row.hosts); out.raw(row.program); text(out, row.path); }
    return core::Result<Section>::success(
        {static_cast<std::uint16_t>(SectionId::name_record), name_record_version, false, std::move(out.bytes())});
}

core::Result<std::optional<NameRecord>> inspect_name_record(const Checkpoint& saved) {
    using Out = std::optional<NameRecord>;
    const auto* section = saved.find(SectionId::name_record);
    if (!section) return core::Result<Out>::success(std::nullopt);
    if (section->version != name_record_version) return fail<Out>("unsupported version " + std::to_string(section->version));
    detail::Reader in(section->bytes);
    NameRecord record;
    std::vector<std::string> classes;
    if (!read_rows(in, classes, 4, [&] { return text(in); }) || !ascending(classes, [](const auto& name) -> const std::string& { return name; }))
        return fail<Out>("damaged class names");
    bool known_class = true;
    const bool types = read_rows(in, record.types, 25, [&] {
        NamedType row;
        row.type = in.u64(); row.use = static_cast<NamedTypeUse>(in.u8());
        const auto index = in.u32();
        if (index < classes.size()) row.object_class = classes[index]; else known_class = false;
        const auto fingerprint = in.take(row.fingerprint.size());
        std::copy(fingerprint.begin(), fingerprint.end(), row.fingerprint.begin());
        row.name = text(in);
        return row;
    });
    if (!types || !known_class) return fail<Out>("damaged types");
    for (auto* rows : {&record.planets, &record.routes})
        if (!read_rows(in, *rows, 12, [&] { NamedObject row; row.id = in.u64(); row.name = text(in); return row; }))
            return fail<Out>("damaged planets or routes");
    if (!read_rows(in, record.factions, 12, [&] {
            NamedFaction row; row.player = in.u32(); row.faction = in.u32(); row.name = text(in); return row; }))
        return fail<Out>("damaged factions");
    if (!read_rows(in, record.abilities, 17, [&] {
            NamedAbility row; row.kind = static_cast<campaign::NumberedAbilityKind>(in.u8()); row.number = in.u64();
            row.type = text(in); row.name = text(in); return row; }))
        return fail<Out>("damaged abilities");
    if (!read_rows(in, record.scripts, 37, [&] {
            NamedScript row; row.hosts = in.u8(); row.program = in.digest(); row.path = text(in); return row; }))
        return fail<Out>("damaged scripts");
    if (in.remaining() != 0) return fail<Out>("trailing bytes");
    if (const auto rule = broken_rule(record); !rule.empty()) return fail<Out>(std::string(rule));
    return core::Result<Out>::success(std::move(record));
}

} // namespace eawr::checkpoint
