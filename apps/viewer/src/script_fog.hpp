#pragma once

// OPC-14 / R-FOG-03: the distance fog master flag that a land battle script sets with Enable_Fog. Engine free.

#include "eawr/platform/live_session.hpp"

#include <optional>

namespace eawr::viewer {

// The flag of an Enable_Fog call (word: 1 or 0); nothing for any other call or word.
[[nodiscard]] inline std::optional<bool> script_fog_flag(const platform::LivePresentationCall& call) {
    if (call.name != "Enable_Fog" || call.arguments.size() != 1) return std::nullopt;
    if (call.arguments[0] == "1") return true;
    if (call.arguments[0] == "0") return false;
    return std::nullopt;
}

} // namespace eawr::viewer
