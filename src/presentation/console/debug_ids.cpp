#include "eawr/presentation/console/debug_ids.hpp"

namespace eawr::presentation::console {

std::string debug_id_text(const std::uint64_t id, const std::string_view name, const std::string_view faction) {
    std::string text = "#" + std::to_string(id);
    if (!name.empty()) { text += ' '; text += name; }
    if (!faction.empty()) { text += " ("; text += faction; text += ')'; }
    return text;
}

std::string debug_id_line(const DebugIdContext& context, const std::uint64_t id, const std::string_view name,
    const std::string_view faction) {
    return debug_id_shown(context) ? debug_id_text(id, name, faction) : std::string{};
}

std::string debug_id_clipboard_text(const std::uint64_t id) { return std::to_string(id); }

std::string debug_id_lines(const DebugIdContext& context, const std::span<const DebugIdEntry> entries, const std::size_t cap) {
    if (!debug_id_shown(context) || entries.empty()) return {};
    std::string text;
    const std::size_t shown = entries.size() < cap ? entries.size() : cap;
    for (std::size_t index = 0; index < shown; ++index) {
        if (!text.empty()) text += '\n';
        text += debug_id_text(entries[index].id, entries[index].name, entries[index].faction);
    }
    if (entries.size() > shown) text += "\n+" + std::to_string(entries.size() - shown) + " more";
    return text;
}

} // namespace eawr::presentation::console
