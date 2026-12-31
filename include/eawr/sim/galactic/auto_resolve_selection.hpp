#pragma once

#include <cstdint>
#include <string>

namespace eawr::sim::galactic {

// #3148: the auto-resolve rules a campaign uses. Kept in the campaign setup, the save, the replay header (tag 20) and the
// multiplayer agreement. The default is the original's solver and is written nowhere, so it reads back from data without it.
enum class AutoResolveSolverId : std::uint8_t { original = 0, modern = 1 };
inline constexpr std::uint32_t auto_resolve_modern_version = 1;
inline constexpr std::uint32_t auto_resolve_original_version = 1;

struct AutoResolveSelection {
    AutoResolveSolverId solver{AutoResolveSolverId::original};
    std::uint32_t version{auto_resolve_original_version};
    std::uint64_t fingerprint{}; // of the tuning values and type profiles the solver reads; the original has none
    bool difficulty_modifiers{true}; // the simulated battle applies the difficulty modifiers of a fought one
    friend bool operator==(const AutoResolveSelection&, const AutoResolveSelection&) = default;
};

// Why this build cannot run a selection; empty when it can.
[[nodiscard]] inline std::string auto_resolve_selection_refusal(const AutoResolveSelection& value) {
    if (value.solver == AutoResolveSolverId::modern) {
        if (value.version != auto_resolve_modern_version) return "unsupported modern auto-resolve version";
        // The lobby compares this opaque fingerprint with locally mounted rules.
        return {};
    }
    if (value.solver != AutoResolveSolverId::original) return "unknown auto-resolve solver";
    if (value.version != auto_resolve_original_version)
        return "original auto-resolve version " + std::to_string(value.version) + " is not supported (this build runs "
            + std::to_string(auto_resolve_original_version) + ")";
    if (value.fingerprint != 0) return "the original auto-resolve has no tuning fingerprint";
    return {};
}

} // namespace eawr::sim::galactic
