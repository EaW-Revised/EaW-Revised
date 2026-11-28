#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "eawr/core/perf_diag/hub.hpp"

namespace eawr::presentation::godot_backend {

// Who states a wish for the hub. Views that can be alive together (the galaxy view and the battle it started) must not
// override each other: each has its own owner and the hub is on while any owner wants it.
enum class DiagOwner : std::size_t { galactic = 0, tactical = 1, command_line = 2 };

// The viewer's one DiagHub (#8058 P4; include/eawr/core/perf_diag/hub.hpp). Main thread only. Never destroyed: a frame
// callback may still run while the process shuts down. Consumers: the F3 overlay (shown), the report (a recorded run:
// --eawr-frame-diag / --eawr-perf-trace) and, with P6, the recorder. Nothing runs while none is on: active() is false
// and every method below returns at once (no ring read, no clock, no allocation).
class DiagHubHost final {
public:
    [[nodiscard]] static DiagHubHost& instance();

    [[nodiscard]] core::perf_diag::DiagHub& hub() noexcept { return hub_; }
    [[nodiscard]] bool active() const noexcept { return hub_.active(); }
    // Idempotent: callers state their wish every frame; a call that does not change the owner's wish does nothing.
    void request(const DiagOwner owner, const core::perf_diag::Consumer who, const bool on) {
        const auto id = static_cast<std::size_t>(owner);
        if (hub_.wished(who, id) != on) hub_.request(who, on, id);
    }
    // Once per presented frame, after the frame side was pushed: the one drain. One bool test while off.
    void pump();
    // The report's "diag_hub" object ("null" while the hub never had data).
    [[nodiscard]] std::string report_json() const;

private:
    DiagHubHost();
    core::perf_diag::DiagHub hub_;
};

// Ties one session's SimFeed to the hub for the owner's lifetime: declare it AFTER the session member, so it detaches
// (and the feed is switched off) before the session is destroyed.
class DiagBinding final {
public:
    explicit DiagBinding(const DiagOwner owner) noexcept : owner_(owner) {}
    DiagBinding(const DiagBinding&) = delete;
    DiagBinding& operator=(const DiagBinding&) = delete;
    // The view ends: its session lets go and its wish goes with it (a view that is gone cannot keep the hub on).
    ~DiagBinding() {
        release();
        DiagHubHost::instance().request(owner_, core::perf_diag::Consumer::overlay, false);
    }
    // Per frame: `feed` is the session's feed, or null when there is no session. Attaches only while the hub is active;
    // detaches when the hub goes idle, the session changes or ends. One bool test and a pointer compare otherwise.
    void sync(core::perf_diag::SimFeed* feed, std::string_view label);
    void release() noexcept;

private:
    DiagOwner owner_;
    core::perf_diag::SimFeed* feed_{};
    int source_{-1};
};

} // namespace eawr::presentation::godot_backend
