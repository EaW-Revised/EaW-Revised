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
// mounted files. Calls whose argument is not a single literal (a name built at run time) and compiled chunks are only
// counted: the scan cannot see their names.
struct ScriptTypeNames final {
    std::vector<std::string> names;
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
// The mounted corpus under those directories; `names` is sorted and unique on return.
[[nodiscard]] core::Result<ScriptTypeNames> script_type_names(const vfs::Vfs& filesystem, bool land = false);

} // namespace eawr::units
