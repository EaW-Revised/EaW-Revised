#pragma once

#include "eawr/vfs/patches.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The merge itself, free of files and mounts: one patch text against the texts it names.
namespace eawr::vfs::patch {

// A change an earlier feature made to the same file.
struct Earlier {
    std::string feature; // PatchFeature::id()
    const PatchEdit* edit{};
};

// A part of a merged text that a feature wrote, by byte. The marks of a text are sorted and do not overlap; what the mod ships has none.
struct Mark {
    std::size_t begin{}, end{};
    std::size_t writer{}; // a number Sources::feature knows, or one of the two below
};
inline constexpr std::size_t this_feature = static_cast<std::size_t>(-2); // the one being applied
inline constexpr std::size_t unknown_writer = static_cast<std::size_t>(-3); // one of several

class Sources {
public:
    virtual ~Sources() = default;
    // The text of a canonical path as the patch's own layer sees it, with the changes of earlier features.
    [[nodiscard]] virtual std::optional<std::string> current(const std::string& path) = 0;
    // The same file as its mod ships it.
    [[nodiscard]] virtual std::optional<std::string> original(const std::string& path) = 0;
    // A file beside the patch, by its path below the patch folder.
    [[nodiscard]] virtual std::optional<std::string> side(const std::string& name) = 0;
    // The texts of every script with this file name (no folder, no extension, lower case). Use mount winners for identical appends.
    [[nodiscard]] virtual std::vector<std::string> scripts(const std::string& name, bool mounted) = 0;
    // What earlier features changed in the file `current` gives, in merge order.
    [[nodiscard]] virtual std::vector<Earlier> earlier(const std::string&) { return {}; }
    // Who wrote what in the text `current` gives, and the PatchFeature::id() of such a writer.
    [[nodiscard]] virtual std::vector<Mark> marks(const std::string&) { return {}; }
    [[nodiscard]] virtual std::string feature(std::size_t) { return {}; }
};

struct Outcome {
    bool identical_append{};
    std::string problem; // empty: the patch applies
    std::map<std::string, std::string> files; // canonical path -> merged text
    std::vector<std::string> notes;
    std::vector<PatchEdit> edits;
    std::map<std::string, std::vector<Mark>> marks; // of the merged texts, with this_feature for its own
};

[[nodiscard]] Outcome apply(std::string_view patch, Sources& sources);

struct Draft {
    std::string problem; // empty: `patch` gives the edited text
    std::string patch;
    std::size_t changes{};
    std::vector<std::string> notes;
};

// The other way round: the patch file that turns `sources.current(path)` into `edited`, checked by merging it. `shown` is the
// path as the patch file writes it, below Data.
[[nodiscard]] Draft draft(const std::string& path, const std::string& shown, const std::string& edited, Sources& sources);

} // namespace eawr::vfs::patch
