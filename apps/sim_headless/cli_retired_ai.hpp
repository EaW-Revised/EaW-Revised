#pragma once

#include <iosfwd>
#include <span>
#include <string_view>

// sim_headless --list-retired-ai <save.eawrsave>: prints, for every AI player of a galactic save, the AI type and whether its
// native provider is retired. Reads the saved lifecycle component only (no game load, no section-version gate, no mod needed),
// so it works on a save of an older or newer build. The save keeps only the retirement reason code: the tick and the original
// diagnostic are an observer log of the session that retired the provider and are not in any save.
namespace sim_headless::cli {

[[nodiscard]] int run_list_retired_ai(std::string_view save_path, std::ostream& out, std::ostream& err);
// The table of one expanded checkpoint (tests).
[[nodiscard]] int list_retired_ai(std::span<const unsigned char> file_bytes, std::string_view path, std::ostream& out, std::ostream& err);

} // namespace sim_headless::cli
