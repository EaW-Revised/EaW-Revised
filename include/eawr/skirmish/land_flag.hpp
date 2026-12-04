#pragma once

// The EAWR_ENABLE_LAND_SKIRMISH build option (#3776 L3): when ON the skirmish setup screen and the LAN lobby
// list land maps. OFF (the release default) leaves every setup list and screen as it was.
#ifndef EAWR_LAND_SKIRMISH
#define EAWR_LAND_SKIRMISH 0
#endif

namespace eawr::skirmish {

inline constexpr bool land_skirmish_enabled = EAWR_LAND_SKIRMISH != 0;

// Borrowed campaign battles have their own admission policy. All standalone live
// land sessions, including saved games and recordings, use this gate.
[[nodiscard]] inline constexpr bool land_session_allowed(bool borrowed_campaign, bool enabled = land_skirmish_enabled) noexcept {
    return borrowed_campaign || enabled;
}

} // namespace eawr::skirmish
