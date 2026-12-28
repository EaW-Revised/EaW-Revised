#pragma once

#include "eawr/core/result.hpp"
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::vfs {
class Vfs;
struct ManifestResolution;
struct PatchFeature;
}
namespace eawr::mods {

inline constexpr std::uint32_t kFileIndexVersion = 3;

struct FileCandidate {
    FileCandidate() = default;
    FileCandidate(std::string layer_key, std::string origin_kind, std::string source_id, std::uint64_t bytes,
                  std::optional<std::string> digest)
        : layer(std::move(layer_key)), origin(std::move(origin_kind)), source(std::move(source_id)), size(bytes),
          sha256(std::move(digest)) {}
    std::string layer;
    std::string origin; // loose or archive, supplied by the VFS
    std::string source;
    std::uint64_t size{};
    std::optional<std::string> sha256; // Only paths with several copies are read and hashed.
    std::string name; // the path as the folder or archive stores it (its case), empty when unknown
    std::uint32_t container{}; // 1 + index into FileIndex::containers; 0 = no readable location
    std::uint64_t offset{};    // of the bytes inside the container
    // Only for the copies of an archive the game does not mount.
    std::string unread; // "replaced" or "unlisted"
    std::string cause;  // the load order row responsible, possibly empty
    friend bool operator==(const FileCandidate&, const FileCandidate&) = default;
};

// A feature whose value a change took over, and that value (vfs::PatchTake).
struct FileTake {
    std::string layer, feature, before;
    friend bool operator==(const FileTake&, const FileTake&) = default;
};

// One change of a submod patch in one file (vfs::PatchEdit).
struct FileEdit {
    std::string action, place, before, after;
    std::vector<FileTake> replaces;
    friend bool operator==(const FileEdit&, const FileEdit&) = default;
};

struct FilePatch {
    std::string feature;
    std::uint64_t changes{};     // all of them; 0: the file already said everything
    std::vector<FileEdit> edits; // the first ones, those that took over a value before the others
    friend bool operator==(const FilePatch&, const FilePatch&) = default;
};

// A file as the patches of one submod make it (docs/submod-patches.md): no file on disk, but the bytes the game reads.
struct PatchedCopy {
    std::size_t base{};              // the candidate it changes
    FileCandidate copy;              // origin "patched"; offset: 1 + index into FileIndex::merged, 0 = too large to keep
    std::vector<FilePatch> features; // in merge order
    friend bool operator==(const PatchedCopy&, const PatchedCopy&) = default;
};

struct FileRow {
    FileRow() = default;
    FileRow(std::string logical_path, std::vector<FileCandidate> copies)
        : path(std::move(logical_path)), candidates(std::move(copies)) {}
    std::string path;
    std::vector<FileCandidate> candidates; // Exact VFS precedence; first is the winner. Empty: only unmounted copies.
    std::vector<FileCandidate> unmounted;  // Copies in archives the game does not mount.
    std::vector<PatchedCopy> patched;      // Strongest submod first; each stands over its base and the weaker patches of it.
    std::string list_cause; // set when the include list in use no longer names this file: the row with that list
    [[nodiscard]] bool identical() const;
    friend bool operator==(const FileRow&, const FileRow&) = default;
};

struct ReplacedArchive {
    std::string layer;
    std::uint64_t files{};
    friend bool operator==(const ReplacedArchive&, const ReplacedArchive&) = default;
};

// One official patch archive name that some root holds.
struct PatchSlot {
    std::string name;   // Patch.meg, Patch2.meg or 64Patch.meg
    std::string holder; // the layer whose archive is mounted
    std::uint64_t files{}, bytes{};
    bool stand_in{}; // empty, or tiny with no path that has another mounted copy
    std::vector<ReplacedArchive> replaced;
    friend bool operator==(const PatchSlot&, const PatchSlot&) = default;
};

struct LayerFiles {
    std::string key;
    std::uint64_t files{}, wins{}, loses{}, only{};
    friend bool operator==(const LayerFiles&, const LayerFiles&) = default;
};

struct FileIndexStats {
    std::uint64_t enumerations{}, candidates_hashed{}, bytes_hashed{};
    friend bool operator==(const FileIndexStats&, const FileIndexStats&) = default;
};

struct FileIndex {
    std::string chain_fingerprint;
    std::vector<LayerFiles> layers;
    std::vector<std::string> containers; // UTF-8 native paths of the loose files and archives the copies are read from
    std::vector<PatchSlot> slots;        // strongest first
    std::vector<FileRow> rows; // Canonical path order, independent of filesystem enumeration order.
    std::vector<std::string> merged; // the texts of the patched copies
    FileIndexStats stats;
    friend bool operator==(const FileIndex&, const FileIndex&) = default;
};

struct FileFilter {
    std::string layer;
    std::string role = "either"; // winner, loser or either, relative to layer when supplied
    std::string type; // ASCII-insensitive filename extension, with or without a dot
    std::string path; // ASCII-insensitive substring of the canonical logical path
    bool conflicts_only = false;
    bool hide_identical = false;
};

struct FileIndexProgress {
    virtual void bytes_read(std::uint64_t done, std::uint64_t total) = 0;

protected:
    ~FileIndexProgress() = default;
};

// Reuses an already-mounted VFS: one enumerate_raw, then exact candidates/read_chunks(candidate).
// Up to four copies are read and hashed at once (one on a spinning disk), 1 MiB of read storage each. A sole copy is
// never opened (include lists aside). No native mod-file writes or second mount. With `chain` (resolve_manifest_chain's
// result behind the mount) the roots are also walked for .meg files the game does not mount, and the patch slots are
// described. `progress` is told, on the calling thread, after each copy hashed, with the bytes done so far and the bytes
// to read in all; this is most of the time of a large mod chain.
// `patches` are the features of the same chain mounted with its patches merged; `filesystem` shows the files themselves.
// With `defer_unique_sizes` a copy whose size no other copy of its path has (it cannot be identical to one) is left
// without a digest, for hash_remaining_copies to read.
[[nodiscard]] core::Result<FileIndex> build_file_index(const vfs::Vfs& filesystem,
    std::span<const std::string> layer_order, std::string chain_fingerprint,
    std::span<const vfs::ManifestResolution> chain = {},
    FileIndexProgress* progress = nullptr, bool defer_unique_sizes = false,
    std::span<const vfs::PatchFeature> patches = {});
// Reads what a deferring build left out, on the calling thread, so that the index equals one built without deferring.
// It reads the files themselves, so it may run beside other work on the mount. False: a mounted copy could not be read,
// and the index must be discarded.
[[nodiscard]] bool hash_remaining_copies(FileIndex& index);
void summarize_file_index(FileIndex& index);
[[nodiscard]] bool matches_file_filter(const FileRow& row, const FileFilter& filter);
[[nodiscard]] std::string file_row_json(const FileRow& row);
[[nodiscard]] std::string file_patches_json(std::span<const FilePatch> patches);
[[nodiscard]] std::string file_layers_json(const FileIndex& index);

// Versioned, length-framed cache in user data only. Invalid/truncated/version-mismatched
// caches are unavailable and rebuilt by load check; no migrations or partial results.
[[nodiscard]] bool write_file_index(std::ostream& output, const FileIndex& index);
[[nodiscard]] std::optional<FileIndex> read_file_index(std::istream& input, std::string_view fingerprint);

} // namespace eawr::mods
