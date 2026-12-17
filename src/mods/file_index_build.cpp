#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/file_index.hpp"
#include "eawr/mods/steam/paths.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace eawr::mods {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t chunk_bytes = 1024 * 1024;
constexpr std::string_view sfx_prefix = "data/audio/sfx";
constexpr std::array<std::string_view, 3> slot_names{"64Patch.meg", "Patch2.meg", "Patch.meg"};
// The XML lists whose entries select the files that are read: a replaced list does not merge the weaker one (ML-16).
constexpr std::array<std::string_view, 9> include_lists{
    "data/xml/gameobjectfiles.xml", "data/xml/hardpointdatafiles.xml", "data/xml/factionfiles.xml",
    "data/xml/campaignfiles.xml", "data/xml/sfxeventfiles.xml", "data/xml/traderoutefiles.xml",
    "data/xml/mousepointerfiles.xml", "data/xml/targetingprioritysetfiles.xml",
    "data/xml/commandbarcomponentfiles.xml"};
// Our own additive list (data/xml.cpp): what it names is read besides the game's list.
constexpr std::string_view additive_list = "data/xml/sfxeventfilesadditions.xml";

std::string lower(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return text;
}

// Where the copies' bytes are, each container once.
class Containers {
public:
    explicit Containers(std::vector<std::string>& names) : names_(names) {}
    std::uint32_t id(const fs::path& file) {
        auto name = steam::path_to_utf8(file);
        const auto [found, added] = ids_.emplace(name, static_cast<std::uint32_t>(names_.size() + 1));
        if (added) names_.push_back(std::move(name));
        return found->second;
    }
private:
    std::vector<std::string>& names_;
    std::map<std::string, std::uint32_t> ids_;
};

// An unmounted copy keeps its own location: the VFS knows nothing about it.
struct Unmounted {
    FileCandidate copy;
    fs::path file;
};

bool hash_range(const fs::path& file, std::uint64_t offset, std::uint64_t size, std::byte* buffer,
                core::Sha256Hasher& hasher) {
    return vfs::read_file_range(file, offset, size, std::span(buffer, chunk_bytes), [&](const std::span<const std::byte> bytes) {
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    });
}

struct ChainFacts {
    std::vector<Unmounted> unmounted; // the copies inside archives the game does not mount
    std::vector<std::string> paths;   // parallel to unmounted: the canonical logical path
    std::vector<PatchSlot> slots;
    std::map<std::string, std::vector<std::string>> slot_paths; // slot name -> the mounted archive's paths
};

core::Result<ChainFacts> inspect_chain(std::span<const vfs::ManifestResolution> chain) {
    ChainFacts result;
    std::map<std::string, std::string> mounted_names; // archive below Data (lower case) -> layer that fills it
    std::set<std::string> mounted_files;
    std::string list_layer; // the current game's manifest
    for (const auto& manifest : chain) {
        const bool fallback = manifest.mount.search_order == vfs::SearchOrder::fallback_game;
        if (!fallback && !manifest.manifest_source_id.empty() && list_layer.empty()) list_layer = manifest.mount.layer_id;
        for (const auto& archive : manifest.mount.active_archives) {
            mounted_files.insert(lower(steam::path_to_utf8(archive.path.lexically_normal())));
            if (fallback) continue;
            FileCandidate probe{manifest.mount.layer_id, "archive", archive.source_id, 0, {}};
            auto name = lower(copy_archive_path(probe));
            std::replace(name.begin(), name.end(), '\\', '/');
            mounted_names.emplace(std::move(name), manifest.mount.layer_id);
        }
    }
    std::map<std::string, std::vector<ReplacedArchive>> replaced_slots;
    for (const auto& manifest : chain) {
        // The base game is a game of its own under the expansion: nothing replaces its archives.
        if (manifest.mount.search_order == vfs::SearchOrder::fallback_game) continue;
        const auto& layer = manifest.mount.layer_id;
        // The game folder may hold archives its own list never named (other languages); those are nobody's doing.
        std::set<std::string> declared;
        if (layer == "expansion") {
            auto own = vfs::resolve_manifest_mount(layer, manifest.mount.data_root);
            if (!own) return core::Result<ChainFacts>::failure(own.error());
            for (const auto& archive : own.value().mount.active_archives) {
                FileCandidate probe{layer, "archive", archive.source_id, 0, {}};
                auto name = lower(copy_archive_path(probe));
                std::replace(name.begin(), name.end(), '\\', '/');
                declared.insert(std::move(name));
            }
        }
        for (const auto& [relative, file] : vfs::find_meg_files(manifest.mount.data_root)) {
            if (mounted_files.contains(lower(steam::path_to_utf8(file.lexically_normal())))) continue;
            const auto name = lower(relative);
            const auto filled = mounted_names.find(name);
            std::string reason, cause;
            if (filled != mounted_names.end()) {
                reason = "replaced";
                cause = patch_slot_row(name);
                if (cause.empty()) cause = filled->second;
            } else {
                if (layer == "expansion" && !declared.contains(name)) continue;
                reason = "unlisted";
                cause = list_layer;
            }
            const auto source = layer + ":Data/" + relative;
            const auto entries = vfs::list_meg_entries(file, source,
                name.starts_with("audio/sfx/") ? std::string(sfx_prefix) : std::string{});
            // A damaged archive the game never opens cannot make the index fail.
            if (!entries) continue;
            if (!patch_slot_row(name).empty())
                replaced_slots[name].push_back({layer, entries.value().size()});
            for (const auto& entry : entries.value()) {
                Unmounted copy{{layer, "archive", source, entry.size, {}}, file};
                copy.copy.name = entry.original_path;
                copy.copy.offset = entry.offset;
                copy.copy.unread = reason;
                copy.copy.cause = cause;
                result.unmounted.push_back(std::move(copy));
                result.paths.push_back(entry.canonical_path);
            }
        }
    }
    for (const auto slot : slot_names) {
        const auto name = lower(std::string(slot));
        const auto filled = mounted_names.find(name);
        if (filled == mounted_names.end()) continue;
        for (const auto& manifest : chain) {
            if (manifest.mount.layer_id != filled->second) continue;
            for (const auto& archive : manifest.mount.active_archives) {
                FileCandidate probe{filled->second, "archive", archive.source_id, 0, {}};
                if (lower(copy_archive_path(probe)) != name) continue;
                const auto entries = vfs::list_meg_entries(archive.path, archive.source_id);
                if (!entries) return core::Result<ChainFacts>::failure(entries.error());
                std::error_code ec;
                const auto bytes = fs::file_size(archive.path, ec);
                PatchSlot described{std::string(slot), filled->second, entries.value().size(),
                    ec ? std::uint64_t{0} : static_cast<std::uint64_t>(bytes), false,
                    replaced_slots[name]};
                for (const auto& entry : entries.value()) result.slot_paths[described.name].push_back(entry.canonical_path);
                result.slots.push_back(std::move(described));
            }
        }
    }
    return core::Result<ChainFacts>::success(std::move(result));
}

// The paths an include list names; nullopt when the bytes are not an XML document.
std::optional<std::set<std::string>> listed_files(const std::string_view list, const std::vector<std::byte>& bytes) {
    const auto entries = vfs::include_list_entries(bytes);
    if (!entries) return {};
    std::set<std::string> names;
    for (std::string value : *entries) {
        std::replace(value.begin(), value.end(), '\\', '/');
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        value = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
        // As the catalog resolves an entry: relative to the list's folder unless it names Data/ itself.
        if (!lower(value).starts_with("data/")) value = std::string(list.substr(0, list.rfind('/') + 1)) + value;
        if (auto canonical = vfs::canonicalize(value)) names.insert(std::move(canonical.value()));
    }
    return names;
}

std::vector<std::byte> read_copy(const FileCandidate& copy, const std::vector<std::string>& containers) {
    constexpr std::uint64_t list_limit = 16ULL * 1024 * 1024;
    if (!copy.container || copy.size == 0 || copy.size > list_limit) return {};
    std::vector<std::byte> bytes;
    std::vector<std::byte> buffer(static_cast<std::size_t>(copy.size));
    const bool read = vfs::read_file_range(steam::path_from_utf8(containers[copy.container - 1]), copy.offset, copy.size,
        buffer, [&](const std::span<const std::byte> piece) { bytes.insert(bytes.end(), piece.begin(), piece.end()); });
    return read ? bytes : std::vector<std::byte>{};
}

// Marks the XML files that an overridden include list names and no list in use does. A file no list ever named is left
// alone: something may open it by name.
void mark_unlisted_xml(FileIndex& index) {
    const auto find = [&](const std::string_view path) -> FileRow* {
        const auto found = std::lower_bound(index.rows.begin(), index.rows.end(), path,
            [](const FileRow& row, const std::string_view value) { return row.path < value; });
        return found != index.rows.end() && found->path == path ? &*found : nullptr;
    };
    std::set<std::string> read;
    std::map<std::string, std::string> dropped; // file -> row of the list in use
    const auto add_winner = [&](const std::string_view list) -> std::optional<std::set<std::string>> {
        const auto* row = find(list);
        if (!row || row->candidates.empty()) return {};
        auto names = listed_files(list, read_copy(row->candidates.front(), index.containers));
        if (names) read.insert(names->begin(), names->end());
        return names;
    };
    static_cast<void>(add_winner(additive_list));
    for (const auto list : include_lists) {
        const auto winner = add_winner(list);
        if (!winner) continue; // an unreadable list in use decides nothing
        const auto* row = find(list);
        const auto owner = mounted_copy_row(row->candidates.front());
        for (std::size_t copy = 1; copy < copy_count(*row); ++copy) {
            const auto names = listed_files(list, read_copy(copy_at(*row, copy), index.containers));
            if (!names) continue;
            for (const auto& name : *names)
                if (!winner->contains(name)) dropped.emplace(name, owner);
        }
    }
    for (const auto& [name, owner] : dropped) {
        if (read.contains(name) || !name.ends_with(".xml")) continue;
        if (auto* row = find(name)) row->list_cause = owner;
    }
}

} // namespace

core::Result<FileIndex> build_file_index(const vfs::Vfs& filesystem,
    std::span<const std::string> layer_order, std::string chain_fingerprint,
    std::span<const vfs::ManifestResolution> chain,
    FileIndexProgress* progress) {
    using Result = core::Result<FileIndex>;
    FileIndex result;
    result.chain_fingerprint = std::move(chain_fingerprint);
    for (const auto& layer : layer_order) result.layers.push_back({layer});
    auto inspected = inspect_chain(chain);
    if (!inspected) return Result::failure(inspected.error());
    auto& other = inspected.value();
    std::map<std::string, std::vector<std::size_t>> unmounted_at;
    for (std::size_t i = 0; i < other.paths.size(); ++i) unmounted_at[other.paths[i]].push_back(i);

    auto raw = filesystem.enumerate_raw();
    if (!raw) return Result::failure(raw.error());
    result.stats.enumerations = 1;
    Containers containers(result.containers);
    // The bytes to hash, from the sizes alone: every copy of a path that has more than one.
    std::uint64_t to_hash = 0, hashed = 0;
    if (progress) {
        const auto& records = raw.value(); // path-sorted
        for (std::size_t first = 0, end = 0; first < records.size(); first = end) {
            std::uint64_t bytes = 0;
            for (end = first; end < records.size() && records[end].canonical_path == records[first].canonical_path; ++end)
                bytes += records[end].size;
            const auto unused = unmounted_at.find(records[first].canonical_path);
            if (unused != unmounted_at.end())
                for (const auto at : unused->second) bytes += other.unmounted[at].copy.size;
            if (end - first > 1 || unused != unmounted_at.end()) to_hash += bytes;
        }
        for (const auto& [path, copies] : unmounted_at) { // the paths only unmounted archives hold
            const auto found = std::lower_bound(records.begin(), records.end(), path,
                [](const vfs::AssetRecord& record, const std::string& value) { return record.canonical_path < value; });
            if (copies.size() < 2 || (found != records.end() && found->canonical_path == path)) continue;
            for (const auto at : copies) to_hash += other.unmounted[at].copy.size;
        }
    }
    const auto advance = [&](const std::uint64_t bytes) {
        hashed += bytes;
        if (progress) progress->bytes_read(hashed, to_hash);
    };
    std::unique_ptr<std::byte[]> buffer; // Allocated once, only when a path needs hashing.
    // One row: the mounted copies (candidates in search order), then the unmounted ones.
    const auto add_row = [&](const std::string& path, const std::vector<vfs::AssetRecord>& mounted) -> core::Result<void> {
        FileRow row{path, {}};
        const auto unused = unmounted_at.find(path);
        const std::size_t copies = mounted.size() + (unused == unmounted_at.end() ? 0 : unused->second.size());
        for (const auto& candidate : mounted) {
            FileCandidate entry{candidate.layer_id, std::string(vfs::to_string(candidate.origin)),
                                candidate.source_id, candidate.size, {}};
            entry.name = candidate.original_path;
            if (const auto where = filesystem.read_location(candidate)) {
                entry.container = containers.id(where->native);
                entry.offset = where->offset;
            }
            if (copies > 1) {
                if (!buffer) buffer = std::make_unique<std::byte[]>(chunk_bytes);
                core::Sha256Hasher hasher;
                const auto read = filesystem.read_chunks(candidate, std::span(buffer.get(), chunk_bytes), [&](const std::span<const std::byte> bytes) {
                    hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
                });
                if (!read) return core::Result<void>::failure(read.error());
                entry.sha256 = hasher.hex_digest();
                ++result.stats.candidates_hashed;
                result.stats.bytes_hashed += candidate.size;
                advance(candidate.size);
            }
            row.candidates.push_back(std::move(entry));
        }
        if (unused != unmounted_at.end()) {
            for (const auto at : unused->second) {
                auto entry = other.unmounted[at].copy;
                entry.container = containers.id(other.unmounted[at].file);
                if (copies > 1) {
                    if (!buffer) buffer = std::make_unique<std::byte[]>(chunk_bytes);
                    core::Sha256Hasher hasher;
                    // An unused archive that cannot be read leaves its copy out rather than failing the index.
                    if (!hash_range(other.unmounted[at].file, entry.offset, entry.size, buffer.get(), hasher)) continue;
                    entry.sha256 = hasher.hex_digest();
                    ++result.stats.candidates_hashed;
                    result.stats.bytes_hashed += entry.size;
                    advance(entry.size);
                }
                row.unmounted.push_back(std::move(entry));
            }
            unmounted_at.erase(unused);
        }
        if (!row.candidates.empty() || !row.unmounted.empty()) result.rows.push_back(std::move(row));
        return core::Result<void>::success();
    };
    // enumerate_raw is path-sorted, but its secondary order is not precedence.
    std::string previous;
    for (const auto& asset : raw.value()) {
        if (asset.canonical_path == previous) continue;
        previous = asset.canonical_path;
        auto candidates = filesystem.candidates(previous);
        if (!candidates) return Result::failure(candidates.error());
        auto added = add_row(previous, candidates.value());
        if (!added) return Result::failure(added.error());
    }
    // Paths that only unmounted archives hold.
    while (!unmounted_at.empty()) {
        const auto path = unmounted_at.begin()->first;
        auto added = add_row(path, {});
        if (!added) return Result::failure(added.error());
    }
    std::sort(result.rows.begin(), result.rows.end(), [](const FileRow& left, const FileRow& right) { return left.path < right.path; });

    for (auto& slot : other.slots) {
        const auto& paths = other.slot_paths[slot.name];
        constexpr std::uint64_t tiny = 4096;
        slot.stand_in = slot.files == 0 || (slot.bytes < tiny && std::all_of(paths.begin(), paths.end(), [&](const auto& path) {
            const auto found = std::lower_bound(result.rows.begin(), result.rows.end(), path,
                [](const FileRow& row, const std::string& value) { return row.path < value; });
            // Copies in archives that are not mounted are read by nobody, so they make no stand-in content.
            return found != result.rows.end() && found->path == path && found->candidates.size() == 1;
        }));
        result.slots.push_back(std::move(slot));
    }
    mark_unlisted_xml(result);
    summarize_file_index(result);
    return Result::success(std::move(result));
}

} // namespace eawr::mods
