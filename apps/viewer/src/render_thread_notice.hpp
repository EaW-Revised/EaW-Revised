#pragma once

#include "eawr/presentation/render_thread_request.hpp"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <atomic>

namespace eawr::presentation::godot_backend {

// The registered line for the removed Safe render-thread request (EAWR-RENDER-0010), at most once per process. Called where
// the viewer sees the engine rendering on the main thread (the particle-lane decision) and where an old launcher's flag
// is found on the command line.
inline void note_safe_render_thread_request(const render_thread_request::Request& request) {
    // A headless run (dummy renderer) renders on the main thread for its own reasons: not a Safe request.
    if (auto* display = godot::DisplayServer::get_singleton(); display == nullptr || display->get_name() == godot::String("headless")) return;
    static std::atomic<bool> logged{false};
    if (logged.exchange(true)) return;
    godot::UtilityFunctions::print(godot::String::utf8(render_thread_request::safe_request_line(request).c_str()));
}

} // namespace eawr::presentation::godot_backend
