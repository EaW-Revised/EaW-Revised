#pragma once

#include "eawr/core/degradation_ledger.hpp"
#include "eawr/platform/live_game_session.hpp"
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <utility>

namespace eawr::presentation::godot_backend {
inline void configure_galactic_error_logging(platform::LiveGameSession::Options& options) {
    options.publication_timing_log = [](std::string_view line) {
        godot::UtilityFunctions::print(godot::String::utf8(line.data(), static_cast<int64_t>(line.size())));
    };
    // Logging only, after the deterministic commit. stderr is not the Godot
    // log sink; both new and restored campaigns install this observer.
    auto previous = std::move(options.tick_diagnostics);
    options.tick_diagnostics = [previous = std::move(previous)](std::span<const core::Diagnostic> rows) {
        if (previous) previous(rows);
        for (const auto& row : rows) {
            if (!core::degradation::is_script_fault_code(row.code) && !row.code.starts_with("EAWR-GCAI-")) continue;
            const auto text = godot::String::utf8(core::format_diagnostic(row).c_str());
            if (row.severity == core::Severity::error) godot::UtilityFunctions::push_error(text);
            else godot::UtilityFunctions::push_warning(text);
        }
    };
}
// #8432: solo real-time play compares no per-tick galactic hash (saves and checkpoints take a fresh one at their tick), so
// its ticks skip the section encode, the scripts' sync digest and the frame-end composition (sim::StateHashPolicy::on_demand).
// A lockstep or co-op match overrides this inside the live session. EAWR_GALACTIC_TICK_HASH_ALWAYS=1 keeps the old
// every-tick hash for an A/B run; the capture that reports the end-state hash keeps it too. EAWR_VERIFY_GALACTIC_HASH and
// EAWR_VERIFY_SCRIPT_HASH_REUSE (the native and script verification oracles) also keep it: they check every tick.
inline void configure_galactic_tick_hash(platform::LiveGameSession::Options& options, const bool solo_real_time, const bool keep_hashes) {
    const auto* os = godot::OS::get_singleton();
    const bool forced = os != nullptr && (os->has_environment("EAWR_GALACTIC_TICK_HASH_ALWAYS") || os->has_environment("EAWR_VERIFY_GALACTIC_HASH")
        || os->has_environment("EAWR_VERIFY_SCRIPT_HASH_REUSE"));
    options.state_hash_policy = solo_real_time && !keep_hashes && !forced ? sim::StateHashPolicy::on_demand : sim::StateHashPolicy::always;
    options.tick_hash_history = 4096; // play reads the last hash only, and a long match must not grow with its length
}
} // namespace eawr::presentation::godot_backend
