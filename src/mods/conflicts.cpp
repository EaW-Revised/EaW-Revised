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

std::size_t copy_count(const FileRow& row) { return row.candidates.size() + row.unmounted.size() + row.patched.size(); }

const PatchedCopy* patched_at(const FileRow& row, const std::size_t copy) {
    const auto others = row.candidates.size() + row.unmounted.size();
    return copy < others ? nullptr : &row.patched[copy - others];
}

const FileCandidate& copy_at(const FileRow& row, const std::size_t copy) {
    if (const auto* patched = patched_at(row, copy)) return patched->copy;
    return copy < row.candidates.size() ? row.candidates[copy] : row.unmounted[copy - row.candidates.size()];
}

std::string copy_row(const FileRow& row, const std::size_t copy) {
    return copy < row.candidates.size() ? mounted_copy_row(row.candidates[copy]) : copy_at(row, copy).layer;
}

std::vector<std::size_t> search_order(const FileRow& row) {
    std::vector<std::size_t> order;
    const auto first_patched = row.candidates.size() + row.unmounted.size();
    for (std::size_t i = 0; i < row.candidates.size(); ++i) {
        for (std::size_t p = 0; p < row.patched.size(); ++p) if (row.patched[p].base == i) order.push_back(first_patched + p);
        order.push_back(i);
    }
    return order;
}

PathView view_path(const FileRow& row) {
    PathView view;
    std::set<std::string> rows, layers;
    // A full copy with the patched ones over it, strongest first.
    struct Stack {
        std::optional<std::size_t> full;
        std::vector<std::size_t> patched;
    };
    std::vector<Stack> stacks(1);
    for (const auto i : search_order(row)) {
        const auto* patched = patched_at(row, i);
        layers.insert(copy_at(row, i).layer);
        const auto key = copy_row(row, i);
        const bool fresh = rows.insert(key).second; // a row's further copies are no conflict with itself
        if (fresh) view.chain.push_back(i);
        auto& stack = stacks.back();
        if (patched) {
            // A mod that patches its own full copy: the two are one.
            if (fresh && copy_row(row, patched->base) == key) stack.full = i;
            else if (fresh) stack.patched.push_back(i);
            continue;
        }
        if (fresh) stack.full = i;
        if (stack.full || !stack.patched.empty()) stacks.emplace_back();
    }
    std::erase_if(stacks, [](const Stack& stack) { return !stack.full && stack.patched.empty(); });
    const auto takes_over = [&](const std::size_t winner, const std::string& layer) {
        for (const auto& patch : patched_at(row, winner)->features)
            for (const auto& edit : patch.edits)
                for (const auto& from : edit.replaces) if (from.layer == layer) return true;
        return false;
    };
    for (std::size_t s = 0; s < stacks.size(); ++s) {
        const auto& [full, patched] = stacks[s];
        for (std::size_t p = 0; p < patched.size(); ++p) {
            if (full) view.links.push_back({patched[p], *full, false});
            for (std::size_t q = p + 1; q < patched.size(); ++q)
                if (takes_over(patched[p], copy_at(row, patched[q]).layer)) view.links.push_back({patched[p], patched[q], true});
        }
        if (s + 1 == stacks.size()) break;
        const auto winner = full ? *full : patched.front();
        const auto& below = stacks[s + 1];
        for (const auto loser : below.patched) view.links.push_back({winner, loser, false});
        if (below.patched.empty()) view.links.push_back({winner, *below.full, false});
    }
    // A file the include list in use dropped: the copy that would be read is not. Weaker copies are overridden as usual.
    view.dropped = !row.list_cause.empty() && !view.chain.empty();
    if (view.dropped)
        view.unread.push_back({view.chain.front(), copy_row(row, view.chain.front()), "list", row.list_cause});
    else if (!stacks.empty()) {
        view.used = stacks.front().patched;
        if (stacks.front().full) view.used.push_back(*stacks.front().full);
    }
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
        const auto add = [&](ConflictItem item) {
            item.path = p;
            if (item.other_copy) {
                item.other = copy_row(row, *item.other_copy);
                item.identical = !patched_at(row, item.copy) && !patched_at(row, *item.other_copy)
                    && same_bytes(copy_at(row, item.copy), copy_at(row, *item.other_copy));
            }
            if (!against.empty() && (section == ConflictSection::never_read ? item.cause : item.other) != against) return;
            if (hide_identical && item.identical) return;
            items.push_back(std::move(item));
        };
        if (section == ConflictSection::never_read) {
            for (const auto& unread : view.unread) {
                if (unread.row != key) continue;
                ConflictItem item;
                item.copy = unread.copy;
                item.reason = unread.reason;
                item.cause = unread.cause;
                // A dropped file has no copy that is used instead.
                if (!view.chain.empty() && !view.dropped) item.other_copy = view.chain.front();
                add(std::move(item));
                break;
            }
            continue;
        }
        const auto own = std::find_if(view.chain.begin(), view.chain.end(), [&](const auto copy) { return copy_row(row, copy) == key; });
        if (own == view.chain.end()) continue;
        ConflictItem item;
        item.copy = *own;
        if (section == ConflictSection::no_conflicts) {
            if (view.chain.size() == 1 && !view.dropped) add(std::move(item));
        } else if (section == ConflictSection::wins) {
            for (const auto& link : view.links) {
                if (link.winner != *own) continue;
                item.other_copy = link.loser;
                item.partial = link.partial;
                add(item);
            }
        } else {
            // The strongest comes last: a launcher from before patches keeps the last one it reads for a path.
            for (auto link = view.links.rbegin(); link != view.links.rend(); ++link) {
                if (link->loser != *own) continue;
                item.other_copy = link->winner;
                item.partial = link->partial;
                add(item);
            }
        }
    }
    return items;
}

std::string conflict_overview_members(const FileIndex& index) {
    std::map<std::string, RowStats> stats;
    std::map<std::pair<std::string, std::string>, PairStats> pairs; // winner, loser
    for (const auto& row : index.rows) {
        const auto view = view_path(row);
        for (const auto copy : view.chain) {
            auto& entry = stats[copy_row(row, copy)];
            ++entry.files;
            if (view.chain.size() == 1 && !view.dropped) ++entry.no_conflicts;
        }
        for (const auto copy : view.used) ++stats[copy_row(row, copy)].used;
        for (const auto& link : view.links) {
            const auto winner = copy_row(row, link.winner);
            const auto loser = copy_row(row, link.loser);
            ++stats[winner].wins;
            ++stats[loser].loses;
            ++pairs[{winner, loser}].files;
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
