#pragma once

#include <godot_cpp/classes/rendering_server.hpp>

namespace eawr::presentation::godot_backend {

// Whether the depth buffer of this card holds floating point numbers: the depth bands of BP-75 need it.
[[nodiscard]] bool holds_floating_depth(godot::RenderingServer& rendering);

} // namespace eawr::presentation::godot_backend
