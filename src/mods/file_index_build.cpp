#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/file_index.hpp"
#include "eawr/mods/steam/paths.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/platform/native_read.hpp"
#include "eawr/vfs/patches.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <tuple>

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

// The sizes that come up more than once among the copies of one path. Only copies of such a size can be identical.
// `unmounted` indexes `all`; either side may be empty.
std::set<std::uint64_t> repeated_sizes(const std::span<const vfs::AssetRecord> mounted,
    const std::vector<std::size_t>* unmounted, const std::vector<Unmounted>& all) {
    std::set<std::uint64_t> seen, repeated;
    const auto add = [&](const std::uint64_t size) { if (!seen.insert(size).second) repeated.insert(size); };
    for (const auto& record : mounted) add(record.size);
    if (unmounted)
        for (const auto at : *unmounted) add(all[at].copy.size);
    return repeated;
}

bool hash_range(const fs::path& file, std::uint64_t offset, std::uint64_t size, std::byte* buffer,
                core::Sha256Hasher& hasher) {
    return vfs::read_file_range(file, offset, size, std::span(buffer, chunk_bytes), [&](const std::span<const std::byte> bytes) {
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    });
}

// One copy to read and hash: a mounted one through the VFS, an unmounted one from its archive.
struct HashJob {
    std::size_t row{}, copy{};
    bool unmounted{};
    vfs::AssetRecord record;        // mounted copies
    fs::path file;                  // unmounted copies
    std::uint64_t offset{}, size{};
    std::string digest;             // empty: the copy could not be read
    std::optional<core::Diagnostic> error;
};

void hash_one(const vfs::Vfs& filesystem, HashJob& job, std::byte* buffer) {
    core::Sha256Hasher hasher;
    if (job.unmounted) {
        if (hash_range(job.file, job.offset, job.size, buffer, hasher)) job.digest = hasher.hex_digest();
        return;
    }
    const auto read = filesystem.read_chunks(job.record, std::span(buffer, chunk_bytes), [&](const std::span<const std::byte> bytes) {
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    });
    if (read) job.digest = hasher.hex_digest();
    else job.error = read.error();
}

// A spinning disk serves one reader at a time: several would make the head seek between their files.
unsigned hash_readers(const std::vector<std::string>& containers) {
    std::set<fs::path> volumes;
    for (const auto& container : containers) {
        const auto file = steam::path_from_utf8(container);
        if (volumes.insert(file.root_name()).second
            && platform::storage_media_of(file) == platform::StorageMedia::rotational) return 1;
    }
    return std::clamp(std::thread::hardware_concurrency(), 1U, 4U);
}

// Runs the jobs on `readers` threads, taking them in order, and calls `done` on this thread for each one finished. A
// mounted copy that cannot be read stops the rest: every job before it has been taken by then.
void hash_copies(const vfs::Vfs& filesystem, std::vector<HashJob>& jobs, const unsigned readers,
                 const std::function<void(const HashJob&)>& done) {
    std::atomic<std::size_t> next{0};
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::size_t> finished;
    std::exception_ptr failure;
    unsigned running = 0;
    const auto work = [&] {
        try {
            const auto buffer = std::make_unique<std::byte[]>(chunk_bytes);
            while (!stop) {
                const auto at = next++;
                if (at >= jobs.size()) break;
                hash_one(filesystem, jobs[at], buffer.get());
                if (jobs[at].error) stop = true;
                const std::lock_guard lock(mutex);
                finished.push_back(at);
                changed.notify_one();
            }
        } catch (...) {
            const std::lock_guard lock(mutex);
            failure = std::current_exception();
            stop = true;
        }
        const std::lock_guard lock(mutex);
        --running;
        changed.notify_one();
    };
    struct Threads {
        std::atomic<bool>& stop;
        std::vector<std::thread> list;
        ~Threads() { // also on an exception out of `done`
            stop = true;
            for (auto& thread : list) thread.join();
        }
    } threads{stop, {}};
    threads.list.reserve(readers);
    for (unsigned i = 0; i < readers; ++i) {
        {
            const std::lock_guard lock(mutex);
            ++running;
        }
        threads.list.emplace_back(work);
    }
    std::unique_lock lock(mutex);
    while (running != 0 || !finished.empty()) {
        changed.wait(lock, [&] { return running == 0 || !finished.empty(); });
        while (!finished.empty()) {
            const auto at = finished.front();
            finished.pop_front();
            lock.unlock();
            done(jobs[at]);
            lock.lock();
        }
    }
    if (failure) std::rethrow_exception(failure);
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
    std::map<std::string, std::string> partly_mounted; // archive of which only one folder is mounted -> that folder
    std::string list_layer; // the current game's manifest
    for (const auto& manifest : chain) {
        const bool fallback = manifest.mount.search_order == vfs::SearchOrder::fallback_game;
        if (!fallback && !manifest.manifest_source_id.empty() && list_layer.empty()) list_layer = manifest.mount.layer_id;
        for (const auto& archive : manifest.mount.active_archives) {
            const auto file = lower(steam::path_to_utf8(archive.path.lexically_normal()));
            if (!archive.only_under.empty()) { partly_mounted.emplace(file, archive.only_under + '/'); continue; }
            mounted_files.insert(file);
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
            const auto native = lower(steam::path_to_utf8(file.lexically_normal()));
            if (mounted_files.contains(native)) continue;
            const auto partly = partly_mounted.find(native);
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
                if (partly != partly_mounted.end() && entry.canonical_path.starts_with(partly->second)) continue;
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

// Text of a patch or a mod file as valid UTF-8 of a bounded length; a byte that is none or a control character becomes '?'.
std::string readable(const std::string_view text) {
    constexpr std::size_t longest = 300;
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xc2 && lead < 0xe0 ? 2 : (lead & 0xf0) == 0xe0 ? 3 : lead >= 0xf0 && lead < 0xf5 ? 4 : 0;
        bool good = length != 0 && at + length <= text.size();
        for (std::size_t i = 1; good && i < length; ++i) good = (static_cast<unsigned char>(text[at + i]) & 0xc0) == 0x80;
        if (good && length > 2) { // no overlong forms, surrogates or values past the last code point
            const auto next = static_cast<unsigned char>(text[at + 1]);
            good = !(lead == 0xe0 && next < 0xa0) && !(lead == 0xed && next > 0x9f) && !(lead == 0xf0 && next < 0x90) && !(lead == 0xf4 && next > 0x8f);
        }
        if (out.size() + (good ? length : 1) > longest) return out + "...";
        if (good && lead >= 0x20) out += text.substr(at, length);
        else out += '?';
        at += good ? length : 1;
    }
    return out;
}

// The changes of one patched copy that the views show. All its features share the room, and what would be missed most comes
// first: one change for every feature that lost a value to them, then the others that took over a value, then the rest.
void keep_edits(PatchedCopy& patched, const std::string& path, const std::vector<const vfs::PatchFeature*>& features) {
    constexpr std::size_t kept_edits = 200, kept_takes = 400;
    struct Candidate { std::size_t rank{}, feature{}; const vfs::PatchEdit* edit{}; };
    std::vector<Candidate> all;
    std::set<std::pair<std::size_t, std::string>> met;
    for (std::size_t i = 0; i < features.size(); ++i) {
        for (const auto& edit : features[i]->edits) {
            if (edit.path != path) continue;
            ++patched.features[i].changes;
            std::size_t rank = edit.replaces.empty() ? 2 : 1;
            for (const auto& take : edit.replaces) if (met.emplace(i, take.feature).second) rank = 0;
            all.push_back({rank, i, &edit});
        }
    }
    const auto by_rank = [](const Candidate& a, const Candidate& b) { return a.rank < b.rank; };
    std::stable_sort(all.begin(), all.end(), by_rank);
    if (all.size() > kept_edits) all.resize(kept_edits);
    std::sort(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) {
        return std::tuple(a.edit->replaces.empty(), a.feature, a.edit) < std::tuple(b.edit->replaces.empty(), b.feature, b.edit);
    });
    std::size_t takes = 0;
    for (const auto& [rank, feature, edit] : all) {
        FileEdit shown{edit->action, readable(edit->place), readable(edit->before), readable(edit->after), {}};
        for (const auto& take : edit->replaces) {
            if (rank != 0 && !shown.replaces.empty() && takes >= kept_takes) break;
            ++takes;
            const auto colon = take.feature.rfind(':'); // a feature's name holds none
            shown.replaces.push_back({take.feature.substr(0, colon), take.feature.substr(colon + 1), readable(take.before)});
        }
        patched.features[feature].edits.push_back(std::move(shown));
    }
}

// Puts what the submod patches make of the files beside the files themselves.
void add_patched_copies(FileIndex& index, const std::span<const vfs::PatchFeature> features) {
    constexpr std::size_t kept_texts = 64U * 1024U * 1024U; // of all files together; the rest is listed without its text
    std::map<std::string, std::size_t> rank; // 0 is the strongest
    for (std::size_t i = 0; i < index.layers.size(); ++i) rank.emplace(index.layers[i].key, i);
    std::size_t kept = 0;
    std::map<FileRow*, std::map<std::string, std::vector<const vfs::PatchFeature*>>> edits; // file -> submod -> its features, as in `patched`
    for (const auto& feature : features) {
        const auto own = rank.find(feature.layer_id);
        if (feature.state != vfs::PatchState::applied || own == rank.end()) continue;
        for (const auto& path : feature.files) {
            const auto row = std::lower_bound(index.rows.begin(), index.rows.end(), path,
                [](const FileRow& entry, const std::string& value) { return entry.path < value; });
            if (row == index.rows.end() || row->path != path) continue;
            // As the merge does: the first copy that is not a stronger mod's (SMP-04).
            const auto base = std::find_if(row->candidates.begin(), row->candidates.end(), [&](const FileCandidate& copy) {
                const auto place = rank.find(copy.layer);
                return place != rank.end() && place->second >= own->second;
            });
            if (base == row->candidates.end()) continue;
            auto patched = std::find_if(row->patched.begin(), row->patched.end(),
                [&](const PatchedCopy& copy) { return copy.copy.layer == feature.layer_id; });
            if (patched == row->patched.end()) { // the features come weakest layer first
                PatchedCopy made;
                made.base = static_cast<std::size_t>(base - row->candidates.begin());
                made.copy = FileCandidate{feature.layer_id, "patched", feature.layer_id + ":patched:" + path, 0, {}};
                made.copy.name = base->name;
                patched = row->patched.insert(row->patched.begin(), std::move(made));
            }
            if (const auto text = feature.merged.find(path); text != feature.merged.end()) {
                const auto& bytes = *text->second;
                patched->copy.size = bytes.size();
                patched->copy.sha256 = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
                if (bytes.size() <= kept_texts - kept) {
                    kept += bytes.size();
                    index.merged.push_back(bytes);
                    patched->copy.offset = index.merged.size();
                }
            }
            patched->features.push_back({feature.name, 0, {}});
            edits[&*row][feature.layer_id].push_back(&feature);
        }
    }
    for (auto& [row, layers] : edits)
        for (auto& patched : row->patched) keep_edits(patched, row->path, layers.at(patched.copy.layer));
}

std::vector<std::byte> read_copy(const FileCandidate& copy, const FileIndex& index) {
    constexpr std::uint64_t list_limit = 16ULL * 1024 * 1024;
    if (copy.origin == "patched") {
        if (!copy.offset) return {};
        const auto bytes = std::as_bytes(std::span(index.merged[copy.offset - 1]));
        return {bytes.begin(), bytes.end()};
    }
    const auto& containers = index.containers;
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
        auto names = listed_files(list, read_copy(copy_at(*row, view_path(*row).chain.front()), index));
        if (names) read.insert(names->begin(), names->end());
        return names;
    };
    static_cast<void>(add_winner(additive_list));
    for (const auto list : include_lists) {
        const auto winner = add_winner(list);
        if (!winner) continue; // an unreadable list in use decides nothing
        const auto* row = find(list);
        const auto used = view_path(*row).chain.front();
        const auto owner = copy_row(*row, used);
        for (std::size_t copy = 0; copy < copy_count(*row); ++copy) {
            if (copy == used) continue;
            const auto names = listed_files(list, read_copy(copy_at(*row, copy), index));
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
    FileIndexProgress* progress, const bool defer_unique_sizes, const std::span<const vfs::PatchFeature> patches) {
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
    // The bytes to hash, from the sizes alone, before any of them is read.
    std::uint64_t to_hash = 0, hashed = 0;
    if (progress) {
        const auto& records = raw.value(); // path-sorted
        const auto count = [&](const std::span<const vfs::AssetRecord> mounted, const std::vector<std::size_t>* unused) {
            const auto twins = repeated_sizes(mounted, unused, other.unmounted);
            const auto add = [&](const std::uint64_t size) { if (!defer_unique_sizes || twins.contains(size)) to_hash += size; };
            for (const auto& record : mounted) add(record.size);
            if (unused)
                for (const auto at : *unused) add(other.unmounted[at].copy.size);
        };
        for (std::size_t first = 0, end = 0; first < records.size(); first = end) {
            for (end = first; end < records.size() && records[end].canonical_path == records[first].canonical_path; ++end) {}
            const auto unused = unmounted_at.find(records[first].canonical_path);
            if (end - first > 1 || unused != unmounted_at.end())
                count(std::span(records).subspan(first, end - first), unused == unmounted_at.end() ? nullptr : &unused->second);
        }
        for (const auto& [path, copies] : unmounted_at) { // the paths only unmounted archives hold
            const auto found = std::lower_bound(records.begin(), records.end(), path,
                [](const vfs::AssetRecord& record, const std::string& value) { return record.canonical_path < value; });
            if (copies.size() < 2 || (found != records.end() && found->canonical_path == path)) continue;
            count({}, &copies);
        }
    }
    std::vector<HashJob> jobs; // read once the rows are listed
    // One row: the mounted copies (candidates in search order), then the unmounted ones.
    const auto add_row = [&](const std::string& path, const std::vector<vfs::AssetRecord>& mounted) {
        FileRow row{path, {}};
        const auto unused = unmounted_at.find(path);
        const std::size_t copies = mounted.size() + (unused == unmounted_at.end() ? 0 : unused->second.size());
        const auto twins = repeated_sizes(mounted, unused == unmounted_at.end() ? nullptr : &unused->second, other.unmounted);
        // A copy without a known location can only be read through the mount, so it is never deferred.
        const auto now = [&](const FileCandidate& entry) {
            return copies > 1 && (!defer_unique_sizes || !entry.container || twins.contains(entry.size));
        };
        for (const auto& candidate : mounted) {
            FileCandidate entry{candidate.layer_id, std::string(vfs::to_string(candidate.origin)),
                                candidate.source_id, candidate.size, {}};
            entry.name = candidate.original_path;
            if (const auto where = filesystem.read_location(candidate)) {
                entry.container = containers.id(where->native);
                entry.offset = where->offset;
            }
            if (now(entry))
                jobs.push_back({result.rows.size(), row.candidates.size(), false, candidate, {}, 0, candidate.size, {}, {}});
            row.candidates.push_back(std::move(entry));
        }
        if (unused != unmounted_at.end()) {
            for (const auto at : unused->second) {
                auto entry = other.unmounted[at].copy;
                entry.container = containers.id(other.unmounted[at].file);
                if (now(entry))
                    jobs.push_back({result.rows.size(), row.unmounted.size(), true, {}, other.unmounted[at].file,
                        entry.offset, entry.size, {}, {}});
                row.unmounted.push_back(std::move(entry));
            }
            unmounted_at.erase(unused);
        }
        if (!row.candidates.empty() || !row.unmounted.empty()) result.rows.push_back(std::move(row));
    };
    // enumerate_raw is path-sorted, but its secondary order is not precedence.
    std::string previous;
    for (const auto& asset : raw.value()) {
        if (asset.canonical_path == previous) continue;
        previous = asset.canonical_path;
        auto candidates = filesystem.candidates(previous);
        if (!candidates) return Result::failure(candidates.error());
        add_row(previous, candidates.value());
    }
    // Paths that only unmounted archives hold.
    while (!unmounted_at.empty()) {
        const auto path = unmounted_at.begin()->first;
        add_row(path, {});
    }
    if (!jobs.empty()) {
        hash_copies(filesystem, jobs, hash_readers(result.containers), [&](const HashJob& job) {
            if (job.digest.empty()) return;
            ++result.stats.candidates_hashed;
            result.stats.bytes_hashed += job.size;
            hashed += job.size;
            if (progress) progress->bytes_read(hashed, to_hash);
        });
    }
    for (const auto& job : jobs) // the first in listing order, whichever thread met it first
        if (job.error) return Result::failure(*job.error);
    // An unused archive that cannot be read leaves its copy out rather than failing the index. Backwards, so the
    // positions of the copies still to be handled stay as recorded.
    for (auto job = jobs.rbegin(); job != jobs.rend(); ++job) {
        auto& row = result.rows[job->row];
        if (!job->digest.empty()) (job->unmounted ? row.unmounted : row.candidates)[job->copy].sha256 = std::move(job->digest);
        else row.unmounted.erase(row.unmounted.begin() + static_cast<std::ptrdiff_t>(job->copy));
    }
    std::erase_if(result.rows, [](const FileRow& row) { return row.candidates.empty() && row.unmounted.empty(); });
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
    add_patched_copies(result, patches);
    mark_unlisted_xml(result);
    summarize_file_index(result);
    return Result::success(std::move(result));
}

bool hash_remaining_copies(FileIndex& index) {
    const auto buffer = std::make_unique<std::byte[]>(chunk_bytes);
    const auto hash = [&](FileCandidate& copy) {
        core::Sha256Hasher hasher;
        if (!copy.container || copy.container > index.containers.size()
            || !hash_range(steam::path_from_utf8(index.containers[copy.container - 1]), copy.offset, copy.size,
                buffer.get(), hasher)) return false;
        copy.sha256 = hasher.hex_digest();
        ++index.stats.candidates_hashed;
        index.stats.bytes_hashed += copy.size;
        return true;
    };
    for (auto& row : index.rows) {
        if (copy_count(row) < 2) continue;
        for (auto& copy : row.candidates)
            if (!copy.sha256 && !hash(copy)) return false;
        // As the build does: an unused archive that cannot be read leaves its copy out.
        std::erase_if(row.unmounted, [&](FileCandidate& copy) { return !copy.sha256 && !hash(copy); });
    }
    std::erase_if(index.rows, [](const FileRow& row) { return row.candidates.empty() && row.unmounted.empty(); });
    return true;
}

} // namespace eawr::mods
