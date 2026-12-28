#pragma once
// The load order view of a file index: which row's copy of a path is read, which rows win and lose against each other,
// and which copies are never read (docs/mods-service-protocol.md, the conflict methods). Pure functions over the index.
#include "eawr/mods/file_index.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::mods {

// "slot:patch.meg" and its two siblings for an archive at a data root bearing an official patch name, else empty.
[[nodiscard]] std::string patch_slot_row(std::string_view archive_below_data);
// The part of an archive copy's source id below Data/ ("Audio/SFX/x.meg"); empty for a loose copy.
[[nodiscard]] std::string copy_archive_path(const FileCandidate& copy);
// The .meg file name of an archive copy; empty for a loose copy.
[[nodiscard]] std::string copy_archive_name(const FileCandidate& copy);
// The load order row a mounted copy counts for: its patch row, or its layer. Unmounted copies count for their layer.
[[nodiscard]] std::string mounted_copy_row(const FileCandidate& copy);

// Copies of a path are numbered mounted first (search order), then unmounted, then patched.
[[nodiscard]] std::size_t copy_count(const FileRow& row);
[[nodiscard]] const FileCandidate& copy_at(const FileRow& row, std::size_t copy);
[[nodiscard]] std::string copy_row(const FileRow& row, std::size_t copy);
// The patches behind a patched copy; null for a file of its own.
[[nodiscard]] const PatchedCopy* patched_at(const FileRow& row, std::size_t copy);
// The mounted and patched copies in the order the game looks, each patched one before the file it changes.
[[nodiscard]] std::vector<std::size_t> search_order(const FileRow& row);

struct UnreadCopy {
    std::size_t copy{};
    std::string row;
    std::string reason; // replaced, unlisted or list
    std::string cause;  // may be empty
};

// One row takes a path from another. A patched copy takes it from the file it changes; a full copy above takes it from the
// patched copies, whose changes are then not used. Patches of one file only meet where they set the same thing.
struct CopyLink {
    std::size_t winner{}, loser{};
    bool partial{}; // two patches of one file: only what both set, everything else of both is used
};

struct PathView {
    std::vector<std::size_t> chain; // each row's strongest mounted or patched copy, strongest first
    std::vector<std::size_t> used;  // the copy that is read and, when it is a patched one, what it is made from
    std::vector<CopyLink> links;    // strongest winner first
    std::vector<UnreadCopy> unread; // one per row whose copy is never read
    bool dropped{};                 // the include list in use no longer names the file, so chain.front() is not read
};

[[nodiscard]] PathView view_path(const FileRow& row);

enum class ConflictSection { wins, loses, never_read, no_conflicts };

struct ConflictItem {
    std::size_t path{}; // index into FileIndex::rows
    std::size_t copy{};
    std::optional<std::size_t> other_copy;
    std::string other; // empty without other_copy
    std::string reason, cause; // never_read only
    bool identical{}; // never with a patched copy
    bool partial{};   // CopyLink::partial
};

// The items of one section of one load order row, in path order. `wins` and `loses` have one item per other row, so a path may
// come more than once (`loses`: the strongest row last). `against` keeps the items with that other row (the cause for never_read).
[[nodiscard]] std::vector<ConflictItem> conflict_items(const FileIndex& index, std::string_view row,
    ConflictSection section, std::string_view against, bool hide_identical);

// The members "rows", "pairs" and "patches" of conflicts.overview, without the surrounding braces.
[[nodiscard]] std::string conflict_overview_members(const FileIndex& index);

} // namespace eawr::mods
