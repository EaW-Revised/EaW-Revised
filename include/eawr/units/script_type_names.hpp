#pragma once

#include "eawr/core/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::vfs { class Vfs; }

namespace eawr::units {

// SSU-09/SSU-10: the type names a mounted script corpus passes to Find_Object_Type as one string literal, or as the first string
// literal of Create_Generic_Object. The scan covers the
// effective Lua files under the directories a tactical session of the domain mounts (see script_type_directories:
// Library, GameObject, FreeStore, Miscellaneous and the domain's AI mode directory; never Story or Interventions, which only
// the galactic story host runs), skips comments and other strings, and
// answers the distinct names upper-cased and sorted, so every peer and every replay derives the same list from the same
// mounted files. Calls whose argument is not a single literal (a name built or picked at run time) are counted, and (#9138)
// the chunk holding one, or a Spawn_Unit call (which takes a type object, so the chunk found its type somewhere), adds its
// own short string literals as `candidates`: a script that keeps its type names in a table and indexes it at run time
// (Thrawn's Revenge's MultiLayer: Find_Object_Type(heights[GameRandom(...)])) still has its names seen. The loader keeps
// only the candidates the catalog declares as game object types. Compiled chunks and names from another chunk are only
// counted: the scan cannot see them.
struct ScriptTypeNames final {
    std::vector<std::string> names;
    // #9138: upper-cased, sorted and unique, without the entries of `names`.
    std::vector<std::string> candidates;
    std::uint64_t candidate_chunks{};
    std::uint64_t files{};
    std::uint64_t bytes{};
    std::uint64_t literal_calls{};
    std::uint64_t other_calls{};
    std::uint64_t compiled_files{};
};

// One Lua chunk's share of the scan (text in, counters and names added).
void scan_script_type_names(std::string_view lua, ScriptTypeNames& out);
// The script directories (lower-case, under data/scripts/) a tactical session of `land` or space mounts.
[[nodiscard]] std::vector<std::string> script_type_directories(bool land);
// The mounted corpus under those directories; `names` and `candidates` are sorted and unique on return.
[[nodiscard]] core::Result<ScriptTypeNames> script_type_names(const vfs::Vfs& filesystem, bool land = false);

} // namespace eawr::units
