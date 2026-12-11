#pragma once

// EawrTray: the build-tray functions a mod's galactic story script may use (docs/ui/tray-lua-api.md). A project
// addition, not retail Lua. A content whose modules name the table gets the two functions in every script host, where
// they do nothing and say so once; the galactic story host replaces them. A content that never names the table gets no
// binding at all, so its saves and state hashes are those of a build without the feature.

#include "eawr/script/authoritative/scheduler.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::script::authoritative {

inline constexpr std::string_view tray_table = "EawrTray";
inline constexpr std::string_view tray_binding_prefix = "EawrTray.";
inline constexpr std::string_view tray_hide_binding = "EawrTray.Hide_Types";
inline constexpr std::string_view tray_selected_binding = "EawrTray.Set_Selected";
// The two functions a mod defines and the engine calls.
inline constexpr std::string_view tray_click_callback = "EawrTray_On_Click";
inline constexpr std::string_view tray_refresh_callback = "EawrTray_On_Refresh";

// A script warning said once per calling instance and text. Diagnostics only: never saved or hashed, and one instance
// runs on one worker at a time, so what is said does not depend on the worker count.
class TrayNotes final {
public:
    void say(BindingContext& context, std::string message) {
        const std::scoped_lock lock(lock_);
        if (said_.size() >= limit || !said_.emplace(context.instance(), message).second) return;
        context.report(codes::script_warning, std::move(message));
    }

private:
    static constexpr std::size_t limit = 256;
    std::mutex lock_;
    std::set<std::pair<std::uint64_t, std::string>> said_;
};

// What a host without a build tray binds under `name`.
[[nodiscard]] Binding tray_noop_binding(std::string_view name);

} // namespace eawr::script::authoritative
