#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

// The Safe render thread is removed: Separate is the only mode. An older launcher (0.1.37) can still start the game with
// the removed request, either as Godot's own flag `--render-thread safe` (before `--`) or as `--safe-render-thread`.
// The request is tolerated for one release: it is ignored and logged once with the registered code below. Nothing is
// read from it except one fact: the engine flag is Godot's own, so the engine then really renders on the main thread
// and the threaded paths must not assume Separate. No setting, no behaviour, no engine patch.
namespace eawr::presentation::render_thread_request {

// The diagnostics registry for the render thread; documented in docs/rendering.md ("Render thread").
inline constexpr std::string_view safe_request_ignored = "EAWR-RENDER-0010";

struct Request {
    bool engine_flag{};  // `--render-thread safe` before `--`: the engine itself runs on the main thread
    bool any{};          // that, or `--safe-render-thread` in either list: log the line
};

[[nodiscard]] inline Request find_safe_request(const std::span<const std::string> engine_args,
                                               const std::span<const std::string> user_args) {
    Request found;
    for (std::size_t i = 0; i < engine_args.size(); ++i) {
        if (engine_args[i] == "--safe-render-thread") found.any = true;
        if (engine_args[i] == "--render-thread" && i + 1 < engine_args.size() && engine_args[i + 1] == "safe")
            found.engine_flag = found.any = true;
    }
    for (const auto& argument : user_args) if (argument == "--safe-render-thread") found.any = true;
    return found;
}

[[nodiscard]] inline std::string safe_request_line(const Request& request) {
    return std::string(safe_request_ignored) + " the Safe render thread is removed and the request is ignored"
        + (request.engine_flag ? "; the engine was started with it, so the threaded paths stay off" : "");
}

} // namespace eawr::presentation::render_thread_request
