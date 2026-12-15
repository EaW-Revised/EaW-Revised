#pragma once
// #10067: what a quit does with a mode whose load has not finished. The load's workers (file reads, prefetch readers,
// preparation futures) belong to the mode's state and to its queued load steps, so destroying either waits for the disk,
// which took minutes on a busy one. The whole state is left alive, without asking which worker is busy, and the process
// is ended at the extension's shutdown.
#include "eawr/core/abandoned_work.hpp"

#include <memory>
#include <optional>

namespace eawr::presentation::godot_backend {

// A session start that was launched and not yet taken over (between begin_start and finish_start) already has a
// simulation thread, which drives the match: take the result and stop it. Waits for the start, as destroying the view
// would. `result` holds a core::Result of the session; both stay owned by the caller.
template<class Future, class Result>
void stop_pending_start(Future& start, std::optional<Result>& result) {
    try {
        if (start.valid()) result = start.get();
    } catch (...) {
        return; // the start threw: there is no session and no thread
    }
    if (result && *result) result->value()->stop();
}

// True: `state` was left alive and the pointer is empty. False: nothing to leave, destroy it as usual.
// `State` has `ready_load` (set while the load is unfinished), `live_session` and `options.lan`. `quiesce` stops what
// must not outlive the mode even so.
template<class State, class Quiesce>
[[nodiscard]] bool leave_unfinished_load(std::unique_ptr<State>& state, const bool quitting, Quiesce&& quiesce) {
    if (!state || !quitting || !state->ready_load) return false;
    quiesce(*state);
    // The match is not destroyed with the state, so its peers are told now. A session's thread owns the link, also one
    // still starting: it stops first.
    if (state->options.lan) {
        if (state->live_session) state->live_session->stop_for_quit();
        state->options.lan->cancel();
    }
    core::AbandonedWork::keep(state);
    return true;
}

} // namespace eawr::presentation::godot_backend
