#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace eawr::script::numeric::test {

// Runs `code` on the P0 hardware-double VM and returns its string result,
// or "error: <message>".
[[nodiscard]] std::string p0_run(std::string_view code);

// `code` compiled to a native chunk, as string.dump gives it; nullopt when it does not compile.
[[nodiscard]] std::optional<std::string> p0_compile(std::string_view code);

} // namespace eawr::script::numeric::test
