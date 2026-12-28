#pragma once
// What a script is in every digest and identity (docs/lua-sandbox.md, CS-06): the program it compiles to, not its bytes.
#include "eawr/script/script_text.hpp"

#include <array>
#include <cstdint>

namespace eawr::script {

// Equal for the source and the compiled form of one script. A script that does not load, refused compiled code too, counts
// by its bytes. Results are kept for the process, so a script is compiled for this once.
[[nodiscard]] std::array<std::uint8_t, 32> program_digest(const ScriptText& script);

// The compiler's message for a source text that does not compile, or an empty text (a vfs::ScriptCheck).
[[nodiscard]] std::string compile_problem(const std::string& path, const std::string& text);

} // namespace eawr::script
