#pragma once

#include <cstdint>

namespace eawr::vfs { class Vfs; }

namespace eawr::campaign {

// Identity of the loaded RevisedAutoResolve.xml rules; zero for the defaults. Separate from the settings header
// so that the viewer does not reach the profile content behind it.
[[nodiscard]] std::uint64_t auto_resolve_file_fingerprint(const vfs::Vfs& files);

} // namespace eawr::campaign
