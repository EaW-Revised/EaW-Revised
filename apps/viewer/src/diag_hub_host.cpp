#include "diag_hub_host.hpp"

#include <chrono>

#include "frame_diag.hpp"

namespace eawr::presentation::godot_backend {

namespace pd = core::perf_diag;

DiagHubHost::DiagHubHost() {
    // The frame side runs while any consumer does (FrameDiag also stays on for its own command-line switches).
    hub_.set_on_active([](void*, const bool on) { FrameDiag::instance().set_hub_wanted(on); });
}

DiagHubHost& DiagHubHost::instance() {
    static DiagHubHost* const value = new DiagHubHost();
    return *value;
}

void DiagHubHost::pump() {
    if (!hub_.active()) return;
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    hub_.pump(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count()));
}

std::string DiagHubHost::report_json() const {
    return pd::hub_view_json(hub_.view());
}

void DiagBinding::sync(pd::SimFeed* const feed, const std::string_view label) {
    DiagHubHost& host = DiagHubHost::instance();
    pd::SimFeed* const wanted = host.active() ? feed : nullptr;
    if (wanted == feed_ && (wanted == nullptr || host.hub().attached(source_))) return;
    release();
    if (wanted == nullptr) return;
    source_ = host.hub().attach_sim(*wanted, label);
    if (source_ > 0) feed_ = wanted;
}

void DiagBinding::release() noexcept {
    // The final drain allocates; this runs from a destructor, so a failure there only loses the last records.
    try {
        if (feed_ != nullptr && source_ > 0) DiagHubHost::instance().hub().detach_sim(source_);
    } catch (...) {
    }
    feed_ = nullptr;
    source_ = -1;
}

} // namespace eawr::presentation::godot_backend
