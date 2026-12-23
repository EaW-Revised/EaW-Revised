#pragma once

#include <initializer_list>
#include <string_view>

namespace eawr::presentation::godot_backend {

inline constexpr int gpu_reset_exit_code = 74;

// Godot reports both symbolic and numeric results. Only accept these in
// diagnostics from the corresponding backend, never in ordinary game text.
inline bool lost_gpu_device(std::string_view file, std::string_view message) {
    if (file.find("d3d12") != file.npos)
        return message.find("0x887a0005") != message.npos || message.find("0x887A0005") != message.npos ||
               message.find("DXGI_ERROR_DEVICE_REMOVED") != message.npos;
    if (file.find("vulkan") == file.npos) return false;
    if (message.find("VK_ERROR_DEVICE_LOST") != message.npos ||
        message.find("Vulkan device was lost") != message.npos) return true;
    for (const std::string_view token : {"VkResult error -4", "VkResult = -4"}) {
        const auto start = message.find(token);
        if (start == message.npos) continue;
        const auto end = start + token.size();
        if (end == message.size() || message[end] < '0' || message[end] > '9') return true;
    }
    return false;
}

void install_gpu_reset_logger();

} // namespace eawr::presentation::godot_backend
