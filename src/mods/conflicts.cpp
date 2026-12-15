#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/steam/text_formats.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <tuple>

namespace eawr::mods {
namespace {
using steam::json_quote;

std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return out;
}

// Strongest first: a later registration wins (ML-08).
constexpr std::array<std::string_view, 3> kSlotNames{"64patch.meg", "patch2.meg", "patch.meg"};

std::string row_kind(std::string_view key) {
    if (key.starts_with("slot:")) return "patch";
    if (key == "builtin:revised") return "revised";
    if (key == "expansion" || key == "base") return std::string(key);
    return "mod";
}

struct RowStats {
    std::uint64_t files{}, used{}, wins{}, loses{}, never_read{}, no_conflicts{};
    std::map<std::tuple<std::string, std::string, std::string>, std::uint64_t> archives; // archive, reason, cause
};
struct PairStats { std::uint64_t files{}, never_read{}; };

bool same_bytes(const FileCandidate& left, const FileCandidate& right) {
    return left.sha256 && right.sha256 && *left.sha256 == *right.sha256;
}
} // namespace

std::string patch_slot_row(const std::string_view archive_below_data) {
    const auto name = lower(archive_below_data);
    for (const auto slot : kSlotNames)
        if (name == slot) return "slot:" + name;
    return {};
}

std::string copy_archive_path(const FileCandidate& copy) {
    if (copy.origin != "archive") return {};
    const auto at = lower(copy.source).rfind(":data/");
    return at == std::string::npos ? copy.source : copy.source.substr(at + 6);
}

std::string copy_archive_name(const FileCandidate& copy) {
    auto path = copy_archive_path(copy);
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string mounted_copy_row(const FileCandidate& copy) {
    // The base game's patch archives are the fallback game's own; only the current game's names are patch rows.
    if (copy.origin == "archive" && copy.layer != "base")
        if (auto slot = patch_slot_row(copy_archive_path(copy)); !slot.empty()) return slot;
    return copy.layer;
}

std::size_t copy_count(const FileRow& row) { return row.candidates.size() + row.unmounted.size(); }

const FileCandidate& copy_at(const FileRow& row, const std::size_t copy) {
    return copy < row.candidates.size() ? row.candidates[copy] : row.unmounted[copy - row.candidates.size()];
}

std::string copy_row(const FileRow& row, const std::size_t copy) {
    return copy < row.candidates.size() ? mounted_copy_row(row.candidates[copy]) : copy_at(row, copy).layer;
}

PathView view_path(const FileRow& row) {
    PathView view;
    std::set<std::string> rows, layers;
    for (std::size_t i = 0; i < row.candidates.size(); ++i) {
        layers.insert(row.candidates[i].layer);
        auto key = mounted_copy_row(row.candidates[i]);
        if (!rows.insert(key).second) continue; // a row's further copies are no conflict with itself
        view.chain.push_back(i);
    }
    // A file the include list in use dropped: the copy that would be read is not. Weaker copies are overridden as usual.
    view.dropped = !row.list_cause.empty() && !view.chain.empty();
    if (view.dropped)
        view.unread.push_back({view.chain.front(), mounted_copy_row(row.candidates[view.chain.front()]), "list", row.list_cause});
    for (std::size_t i = 0; i < row.unmounted.size(); ++i) {
        const auto& copy = row.unmounted[i];
        // Dead for a folder only when the game mounts no other copy of the path from it.
        if (!layers.insert(copy.layer).second || !rows.insert(copy.layer).second) continue;
        view.unread.push_back({row.candidates.size() + i, copy.layer, copy.unread, copy.cause});
    }
    return view;
}

std::vector<ConflictItem> conflict_items(const FileIndex& index, const std::string_view key,
    const ConflictSection section, const std::string_view against, const bool hide_identical) {
    std::vector<ConflictItem> items;
    for (std::size_t p = 0; p < index.rows.size(); ++p) {
        const auto& row = index.rows[p];
        const auto view = view_path(row);
        ConflictItem item;
        item.path = p;
        bool found = false;
        if (section == ConflictSection::never_read) {
            for (const auto& unread : view.unread) {
                if (unread.row != key) continue;
                item.copy = unread.copy;
                item.reason = unread.reason;
                item.cause = unread.cause;
                // A dropped file has no copy that is used instead.
                if (!view.chain.empty() && !view.dropped) item.other_copy = view.chain.front();
                found = true;
                break;
            }
        } else {
            for (std::size_t i = 0; i < view.chain.size(); ++i) {
                if (mounted_copy_row(row.candidates[view.chain[i]]) != key) continue;
                item.copy = view.chain[i];
                if (section == ConflictSection::wins) {
                    found = i + 1 < view.chain.size();
                    if (found) item.other_copy = view.chain[i + 1];
                } else if (section == ConflictSection::loses) {
                    found = i > 0;
                    if (found) item.other_copy = view.chain[i - 1];
                } else {
                    found = view.chain.size() == 1 && !view.dropped;
                }
                break;
            }
        }
        if (!found) continue;
        if (item.other_copy) {
            item.other = copy_row(row, *item.other_copy);
            item.identical = same_bytes(copy_at(row, item.copy), copy_at(row, *item.other_copy));
        }
        if (!against.empty() && (section == ConflictSection::never_read ? item.cause : item.other) != against) continue;
        if (hide_identical && item.identical) continue;
        items.push_back(std::move(item));
    }
    return items;
}

std::string conflict_overview_members(const FileIndex& index) {
    std::map<std::string, RowStats> stats;
    std::map<std::pair<std::string, std::string>, PairStats> pairs; // winner, loser
    for (const auto& row : index.rows) {
        const auto view = view_path(row);
        for (std::size_t i = 0; i < view.chain.size(); ++i) {
            const auto key = mounted_copy_row(row.candidates[view.chain[i]]);
            auto& entry = stats[key];
            ++entry.files;
            if (i == 0 && !view.dropped) ++entry.used;
            if (view.chain.size() == 1 && !view.dropped) ++entry.no_conflicts;
            if (i > 0) ++entry.loses;
            if (i + 1 < view.chain.size()) {
                ++entry.wins;
                ++pairs[{key, mounted_copy_row(row.candidates[view.chain[i + 1]])}].files;
            }
        }
        for (const auto& unread : view.unread) {
            auto& entry = stats[unread.row];
            if (unread.reason != "list") ++entry.files;
            ++entry.never_read;
            if (unread.reason != "list") {
                const auto archive = copy_archive_path(copy_at(row, unread.copy));
                if (!archive.empty()) ++entry.archives[{archive, unread.reason, unread.cause}];
            }
            if (!unread.cause.empty() && unread.cause != unread.row) ++pairs[{unread.cause, unread.row}].never_read;
        }
    }
    std::vector<std::string> order;
    for (const auto name : kSlotNames) {
        const auto found = std::find_if(index.slots.begin(), index.slots.end(),
            [&](const auto& slot) { return lower(slot.name) == name; });
        if (found != index.slots.end()) order.push_back("slot:" + std::string(name));
    }
    for (const auto& layer : index.layers) order.push_back(layer.key);

    std::string out = "\"rows\":[";
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto& entry = stats[order[i]];
        if (i) out += ',';
        out += "{\"row\":" + json_quote(order[i]) + ",\"kind\":" + json_quote(row_kind(order[i]))
            + ",\"wins\":" + std::to_string(entry.wins) + ",\"loses\":" + std::to_string(entry.loses)
            + ",\"never_read\":" + std::to_string(entry.never_read)
            + ",\"no_conflicts\":" + std::to_string(entry.no_conflicts) + ",\"used\":" + std::to_string(entry.used)
            + ",\"nothing_read\":" + (entry.files && !entry.used ? "true" : "false") + ",\"never_read_archives\":[";
        bool first = true;
        for (const auto& [what, files] : entry.archives) {
            if (!first) out += ',';
            first = false;
            out += "{\"archive\":" + json_quote(std::get<0>(what)) + ",\"reason\":" + json_quote(std::get<1>(what))
                + ",\"cause\":" + json_quote(std::get<2>(what)) + ",\"files\":" + std::to_string(files) + '}';
        }
        out += "]}";
    }
    out += "],\"pairs\":[";
    bool first = true;
    for (const auto& [who, count] : pairs) {
        if (!first) out += ',';
        first = false;
        out += "{\"winner\":" + json_quote(who.first) + ",\"loser\":" + json_quote(who.second)
            + ",\"files\":" + std::to_string(count.files) + ",\"never_read\":" + std::to_string(count.never_read) + '}';
    }
    out += "],\"patches\":[";
    first = true;
    for (const auto name : kSlotNames) {
        for (const auto& slot : index.slots) {
            if (lower(slot.name) != name) continue;
            if (!first) out += ',';
            first = false;
            out += "{\"row\":" + json_quote("slot:" + std::string(name)) + ",\"name\":" + json_quote(slot.name)
                + ",\"holder\":" + json_quote(slot.holder) + ",\"files\":" + std::to_string(slot.files)
                + ",\"bytes\":" + std::to_string(slot.bytes) + ",\"stand_in\":" + (slot.stand_in ? "true" : "false")
                + ",\"replaced\":[";
            for (std::size_t i = 0; i < slot.replaced.size(); ++i) {
                if (i) out += ',';
                out += "{\"layer\":" + json_quote(slot.replaced[i].layer)
                    + ",\"files\":" + std::to_string(slot.replaced[i].files) + '}';
            }
            out += "]}";
        }
    }
    return out + ']';
}

} // namespace eawr::mods
