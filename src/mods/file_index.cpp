#include "eawr/mods/file_index.hpp"
#include "eawr/mods/steam/text_formats.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <istream>
#include <limits>
#include <map>
#include <ostream>
#include <set>

namespace eawr::mods {
namespace {
using J = steam::JsonValue;
using steam::json_quote;
constexpr std::string_view magic = "EAWR-FILES\n";
constexpr std::size_t record_limit = 1024 * 1024; // A row must also fit the service's line framing.
constexpr std::size_t merged_limit = 64 * 1024 * 1024; // The text of a patched copy.

std::string lower(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return text;
}
bool digest(std::string_view text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
std::string candidate_json(const FileCandidate& c, std::string_view role, const FileCandidate& winner, bool shared) {
    return "{\"layer\":" + json_quote(c.layer) + ",\"origin\":" + json_quote(c.origin)
        + ",\"source\":" + json_quote(c.source) + ",\"size\":" + std::to_string(c.size)
        + ",\"sha256\":" + (shared && c.sha256 ? json_quote(*c.sha256) : "null")
        + ",\"role\":" + json_quote(role) + ",\"identical_to_winner\":"
        + (shared && (&c == &winner || (c.sha256 && winner.sha256 && c.sha256 == winner.sha256)) ? "true}" : "false}");
}
void number(std::ostream& output, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) output.put(static_cast<char>((value >> shift) & 255u));
}
std::optional<std::uint64_t> number(std::istream& input) {
    std::uint64_t value{};
    for (unsigned shift = 0; shift < 64; shift += 8) {
        const auto c = input.get();
        if (c == std::char_traits<char>::eof()) return {};
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(c)) << shift;
    }
    return value;
}
bool text(std::ostream& output, const std::string& value, const std::size_t limit = record_limit) {
    if (value.size() > limit) return false;
    number(output, value.size());
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
    return static_cast<bool>(output);
}
std::optional<std::string> text(std::istream& input, const std::size_t limit = record_limit) {
    const auto size = number(input);
    if (!size || *size > limit) return {};
    std::string value(static_cast<std::size_t>(*size), '\0');
    input.read(value.data(), static_cast<std::streamsize>(value.size()));
    if (!input) return {};
    return value;
}
std::optional<std::uint64_t> count(const J* value) {
    if (!value || value->kind != J::Kind::number || !std::isfinite(value->number)
        || value->number < 0 || value->number > 9007199254740991.0 || std::floor(value->number) != value->number) return {};
    return static_cast<std::uint64_t>(value->number);
}
std::string cache_copy_json(const FileCandidate& c) {
    std::string out = "{\"layer\":" + json_quote(c.layer) + ",\"origin\":" + json_quote(c.origin)
        + ",\"source\":" + json_quote(c.source) + ",\"size\":" + std::to_string(c.size)
        + ",\"sha256\":" + (c.sha256 ? json_quote(*c.sha256) : "null") + ",\"name\":" + json_quote(c.name)
        + ",\"container\":" + std::to_string(c.container) + ",\"offset\":" + std::to_string(c.offset);
    if (!c.unread.empty()) out += ",\"unread\":" + json_quote(c.unread) + ",\"cause\":" + json_quote(c.cause);
    return out + '}';
}
std::string cache_row_json(const FileRow& row) {
    std::string out = "{\"path\":" + json_quote(row.path) + ",\"list_cause\":" + json_quote(row.list_cause);
    const auto copies = [&](std::string_view key, const std::vector<FileCandidate>& list) {
        out += ",\"" + std::string(key) + "\":[";
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (i) out += ',';
            out += cache_copy_json(list[i]);
        }
        out += ']';
    };
    copies("candidates", row.candidates);
    copies("unmounted", row.unmounted);
    if (row.patched.empty()) return out + '}';
    out += ",\"patched\":[";
    for (const auto& patched : row.patched) {
        if (out.back() != '[') out += ',';
        out += "{\"base\":" + std::to_string(patched.base) + ",\"copy\":" + cache_copy_json(patched.copy)
            + ",\"features\":" + file_patches_json(patched.features) + '}';
    }
    return out + "]}";
}
std::optional<FileCandidate> parse_copy(const J& entry, const std::set<std::string>& layers, std::size_t containers,
                                        bool unmounted) {
    const auto* layer = entry.string_member("layer");
    const auto* origin = entry.string_member("origin");
    const auto* source = entry.string_member("source");
    const auto* name = entry.string_member("name");
    const auto size = count(entry.member("size"));
    const auto container = count(entry.member("container"));
    const auto offset = count(entry.member("offset"));
    const auto* sha = entry.member("sha256");
    if (!layer || !layers.contains(*layer) || !origin || (*origin != "loose" && *origin != "archive" && *origin != "patched") || !source || !name
        || !size || !container || *container > containers || !offset || !sha) return {};
    FileCandidate candidate{*layer, *origin, *source, *size, {}};
    candidate.name = *name;
    candidate.container = static_cast<std::uint32_t>(*container);
    candidate.offset = *offset;
    if (sha->kind == J::Kind::string) {
        if (!digest(sha->string)) return {};
        candidate.sha256 = sha->string;
    } else if (sha->kind != J::Kind::null) return {};
    if (unmounted) {
        const auto* unread = entry.string_member("unread");
        const auto* cause = entry.string_member("cause");
        if (!unread || (*unread != "replaced" && *unread != "unlisted") || !cause) return {};
        candidate.unread = *unread;
        candidate.cause = *cause;
    }
    return candidate;
}
std::optional<std::vector<FilePatch>> parse_patches(const J* list) {
    if (!list || list->kind != J::Kind::array || list->array.empty()) return {};
    std::vector<FilePatch> patches;
    for (const auto& entry : list->array) {
        const auto* feature = entry.string_member("feature");
        const auto changes = count(entry.member("changes"));
        const auto* edits = entry.member("edits");
        if (!feature || !changes || !edits || edits->kind != J::Kind::array || edits->array.size() > *changes) return {};
        FilePatch patch{*feature, *changes, {}};
        for (const auto& one : edits->array) {
            const auto* action = one.string_member("action");
            const auto* place = one.string_member("place");
            const auto* before = one.string_member("before");
            const auto* after = one.string_member("after");
            const auto* replaces = one.member("replaces");
            if (!action || !place || !before || !after || !replaces) return {};
            FileEdit edit{*action, *place, *before, *after, {}};
            const auto take = [&](const J& from, const std::string* value) {
                const auto* layer = from.string_member("layer");
                const auto* name = from.string_member("feature");
                if (!layer || !name || layer->empty() || !value) return false;
                edit.replaces.push_back({*layer, *name, *value});
                return true;
            };
            if (replaces->kind != J::Kind::null && !take(*replaces, before)) return {};
            if (const auto* also = one.member("also_replaces")) {
                if (also->kind != J::Kind::array || edit.replaces.empty()) return {};
                for (const auto& from : also->array) if (!take(from, from.string_member("before"))) return {};
            }
            patch.edits.push_back(std::move(edit));
        }
        patches.push_back(std::move(patch));
    }
    return patches;
}
std::optional<FileRow> parse_row(const J& value, const std::set<std::string>& layers, std::size_t containers) {
    const auto* path = value.string_member("path");
    const auto* list_cause = value.string_member("list_cause");
    const auto* candidates = value.member("candidates");
    const auto* unmounted = value.member("unmounted");
    if (!path || path->empty() || !list_cause || !candidates || candidates->kind != J::Kind::array || !unmounted
        || unmounted->kind != J::Kind::array || (candidates->array.empty() && unmounted->array.empty())) return {};
    FileRow row{*path, {}};
    row.list_cause = *list_cause;
    const bool shared = candidates->array.size() + unmounted->array.size() > 1;
    for (const bool other : {false, true}) {
        for (const auto& entry : (other ? unmounted : candidates)->array) {
            auto copy = parse_copy(entry, layers, containers, other);
            if (!copy || copy->origin == "patched" || (shared && !copy->sha256)) return {};
            (other ? row.unmounted : row.candidates).push_back(std::move(*copy));
        }
    }
    if (const auto* patched = value.member("patched")) {
        if (patched->kind != J::Kind::array) return {};
        for (const auto& entry : patched->array) {
            const auto base = count(entry.member("base"));
            const auto* encoded = entry.member("copy");
            auto copy = encoded ? parse_copy(*encoded, layers, containers, false) : std::nullopt;
            auto features = parse_patches(entry.member("features"));
            if (!base || *base >= row.candidates.size() || !copy || copy->origin != "patched" || !features) return {};
            row.patched.push_back({static_cast<std::size_t>(*base), std::move(*copy), std::move(*features)});
        }
    }
    return row;
}
std::string slot_json(const PatchSlot& slot) {
    std::string out = "{\"name\":" + json_quote(slot.name) + ",\"holder\":" + json_quote(slot.holder)
        + ",\"files\":" + std::to_string(slot.files) + ",\"bytes\":" + std::to_string(slot.bytes)
        + ",\"stand_in\":" + (slot.stand_in ? "true" : "false") + ",\"replaced\":[";
    for (std::size_t i = 0; i < slot.replaced.size(); ++i) {
        if (i) out += ',';
        out += "{\"layer\":" + json_quote(slot.replaced[i].layer) + ",\"files\":" + std::to_string(slot.replaced[i].files) + '}';
    }
    return out + "]}";
}
std::optional<PatchSlot> parse_slot(const J& value) {
    const auto* name = value.string_member("name");
    const auto* holder = value.string_member("holder");
    const auto files = count(value.member("files"));
    const auto bytes = count(value.member("bytes"));
    const auto* stand_in = value.member("stand_in");
    const auto* replaced = value.member("replaced");
    if (!name || !holder || !files || !bytes || !stand_in || stand_in->kind != J::Kind::boolean || !replaced
        || replaced->kind != J::Kind::array) return {};
    PatchSlot slot{*name, *holder, *files, *bytes, stand_in->boolean, {}};
    for (const auto& entry : replaced->array) {
        const auto* layer = entry.string_member("layer");
        const auto entries = count(entry.member("files"));
        if (!layer || !entries) return {};
        slot.replaced.push_back({*layer, *entries});
    }
    return slot;
}
} // namespace

std::string file_patches_json(const std::span<const FilePatch> patches) {
    std::string out = "[";
    for (const auto& patch : patches) {
        if (out.size() > 1) out += ',';
        out += "{\"feature\":" + json_quote(patch.feature) + ",\"changes\":" + std::to_string(patch.changes) + ",\"edits\":[";
        for (const auto& edit : patch.edits) {
            if (out.back() != '[') out += ',';
            const auto who = [](const FileTake& from) { return "{\"layer\":" + json_quote(from.layer) + ",\"feature\":" + json_quote(from.feature); };
            out += "{\"action\":" + json_quote(edit.action) + ",\"place\":" + json_quote(edit.place) + ",\"before\":" + json_quote(edit.before)
                + ",\"after\":" + json_quote(edit.after) + ",\"replaces\":" + (edit.replaces.empty() ? "null" : who(edit.replaces.front()) + '}');
            if (edit.replaces.size() > 1) {
                out += ",\"also_replaces\":[";
                for (std::size_t i = 1; i < edit.replaces.size(); ++i)
                    out += (i > 1 ? "," : "") + who(edit.replaces[i]) + ",\"before\":" + json_quote(edit.replaces[i].before) + '}';
                out += ']';
            }
            out += '}';
        }
        out += "]}";
    }
    return out + ']';
}

bool FileRow::identical() const {
    return candidates.size() > 1 && candidates.front().sha256
        && std::all_of(candidates.begin() + 1, candidates.end(), [&](const auto& candidate) {
            return candidate.sha256 == candidates.front().sha256;
        });
}

void summarize_file_index(FileIndex& index) {
    std::map<std::string, std::size_t> positions;
    for (std::size_t i = 0; i < index.layers.size(); ++i) {
        auto& layer = index.layers[i];
        positions[layer.key] = i;
        layer.files = layer.wins = layer.loses = layer.only = 0;
    }
    for (const auto& row : index.rows) {
        std::set<std::string> providers;
        for (const auto& candidate : row.candidates) providers.insert(candidate.layer);
        for (const auto& key : providers) {
            if (!positions.contains(key)) {
                positions[key] = index.layers.size();
                index.layers.push_back({key});
            }
            auto& layer = index.layers[positions.at(key)];
            ++layer.files;
            if (providers.size() == 1) ++layer.only;
            else if (row.candidates.front().layer == key) ++layer.wins;
            else ++layer.loses;
        }
    }
}

bool matches_file_filter(const FileRow& row, const FileFilter& filter) {
    // files.page lists what the game mounts; paths with only unmounted copies belong to the conflict methods.
    if (row.candidates.empty() || (filter.conflicts_only && row.candidates.size() < 2)
        || (filter.hide_identical && row.identical())) return false;
    if (!filter.path.empty() && row.path.find(lower(filter.path)) == std::string::npos) return false;
    if (!filter.type.empty()) {
        auto type = lower(filter.type);
        if (type.front() != '.') type.insert(type.begin(), '.');
        if (!row.path.ends_with(type)) return false;
    }
    for (std::size_t i = 0; i < row.candidates.size(); ++i) {
        if (!filter.layer.empty() && row.candidates[i].layer != filter.layer) continue;
        if (filter.role == "either" || (filter.role == "winner" && i == 0) || (filter.role == "loser" && i > 0)) return true;
    }
    return false;
}

std::string file_row_json(const FileRow& row) {
    if (row.candidates.empty()) return "{}";
    const auto& winner = row.candidates.front();
    const std::string_view role = row.candidates.size() == 1 ? "only" : "win";
    const bool shared = row.candidates.size() > 1;
    std::string out = "{\"path\":" + json_quote(row.path) + ",\"winner\":" + candidate_json(winner, role, winner, shared) + ",\"candidates\":[";
    for (std::size_t i = 0; i < row.candidates.size(); ++i) {
        if (i) out += ',';
        out += candidate_json(row.candidates[i], i == 0 ? role : "lose", winner, shared);
    }
    return out + "],\"identical\":" + (row.identical() ? "true}" : "false}");
}

std::string file_layers_json(const FileIndex& index) {
    std::string out = "[";
    for (const auto& layer : index.layers) {
        if (out.size() > 1) out += ',';
        out += "{\"key\":" + json_quote(layer.key) + ",\"files\":" + std::to_string(layer.files)
            + ",\"wins\":" + std::to_string(layer.wins) + ",\"loses\":" + std::to_string(layer.loses)
            + ",\"only\":" + std::to_string(layer.only) + '}';
    }
    return out + ']';
}

bool write_file_index(std::ostream& output, const FileIndex& index) {
    if (!digest(index.chain_fingerprint)) return false;
    output.write(magic.data(), static_cast<std::streamsize>(magic.size()));
    number(output, kFileIndexVersion);
    if (!text(output, index.chain_fingerprint)) return false;
    number(output, index.layers.size());
    for (const auto& layer : index.layers) if (!text(output, layer.key)) return false;
    number(output, index.containers.size());
    for (const auto& container : index.containers) if (!text(output, container)) return false;
    number(output, index.slots.size());
    for (const auto& slot : index.slots) if (!text(output, slot_json(slot))) return false;
    number(output, index.rows.size());
    for (const auto& row : index.rows) if (!text(output, cache_row_json(row))) return false;
    number(output, index.merged.size());
    for (const auto& merged : index.merged) if (!text(output, merged, merged_limit)) return false;
    return static_cast<bool>(output);
}

std::optional<FileIndex> read_file_index(std::istream& input, std::string_view fingerprint) {
    std::array<char, magic.size()> header{};
    input.read(header.data(), static_cast<std::streamsize>(header.size()));
    if (!input || std::string_view(header.data(), header.size()) != magic || number(input) != kFileIndexVersion) return {};
    auto key = text(input);
    if (!key || !digest(*key) || *key != fingerprint) return {};
    FileIndex index;
    index.chain_fingerprint = std::move(*key);
    std::set<std::string> layers;
    const auto layer_count = number(input);
    if (!layer_count) return {};
    for (std::uint64_t i = 0; i < *layer_count; ++i) {
        auto layer = text(input);
        if (!layer || layer->empty() || !layers.insert(*layer).second) return {};
        index.layers.push_back({std::move(*layer)});
    }
    const auto container_count = number(input);
    if (!container_count) return {};
    for (std::uint64_t i = 0; i < *container_count; ++i) {
        auto container = text(input);
        if (!container) return {};
        index.containers.push_back(std::move(*container));
    }
    const auto slot_count = number(input);
    if (!slot_count || *slot_count > 3) return {};
    for (std::uint64_t i = 0; i < *slot_count; ++i) {
        auto encoded = text(input);
        const auto value = encoded ? steam::parse_json(*encoded) : std::nullopt;
        auto slot = value ? parse_slot(*value) : std::nullopt;
        if (!slot) return {};
        index.slots.push_back(std::move(*slot));
    }
    const auto row_count = number(input);
    if (!row_count) return {};
    for (std::uint64_t i = 0; i < *row_count; ++i) {
        auto encoded = text(input);
        const auto value = encoded ? steam::parse_json(*encoded) : std::nullopt;
        auto row = value ? parse_row(*value, layers, index.containers.size()) : std::nullopt;
        if (!row || (!index.rows.empty() && index.rows.back().path >= row->path)) return {};
        if (row->candidates.size() + row->unmounted.size() > 1) {
            index.stats.candidates_hashed += row->candidates.size() + row->unmounted.size();
            for (const auto* copies : {&row->candidates, &row->unmounted})
                for (const auto& candidate : *copies) index.stats.bytes_hashed += candidate.size;
        }
        index.rows.push_back(std::move(*row));
    }
    const auto merged_count = number(input);
    if (!merged_count) return {};
    for (std::uint64_t i = 0; i < *merged_count; ++i) {
        auto merged = text(input, merged_limit);
        if (!merged) return {};
        index.merged.push_back(std::move(*merged));
    }
    for (const auto& row : index.rows)
        for (const auto& patched : row.patched) {
            const auto at = patched.copy.offset;
            if (at > index.merged.size() || (at != 0 && index.merged[at - 1].size() != patched.copy.size)) return {};
        }
    if (input.peek() != std::char_traits<char>::eof()) return {};
    index.stats.enumerations = 1;
    summarize_file_index(index);
    return index;
}

} // namespace eawr::mods
