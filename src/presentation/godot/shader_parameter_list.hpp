#pragma once

#include "eawr/presentation/render_sync.hpp"

#include <cstdint>
#include <mutex>
#include <unordered_map>

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/typed_array.hpp>

namespace eawr::presentation::godot_backend {

namespace detail {

// The lists already read, by shader RID. An engine RID is never handed out twice, and every shader this adapter
// reflects has its code set once, right after it is created, so an entry never goes stale. Never destroyed: its
// Variants must not be released after the engine has shut down.
struct ShaderParameterListCache final {
    std::mutex mutex;
    std::unordered_map<std::uint64_t, godot::TypedArray<godot::Dictionary>> lists;
};
[[nodiscard]] inline ShaderParameterListCache& shader_parameter_list_cache() {
    static auto* const cache = new ShaderParameterListCache();
    return *cache;
}

} // namespace detail

// The reflected uniform list of a compiled shader. With a separate render thread the engine call makes this thread
// wait for the render thread, so each shader is asked once and later readers (the compile check, the uniform
// reflection, the fog stage contract) share the answer; the first ask shows in the frame's render_sync attribution.
// An empty list (the compiler refused the source) is never kept, so a retry asks again.
[[nodiscard]] inline godot::TypedArray<godot::Dictionary> shader_parameter_list(
    godot::RenderingServer& rendering, const godot::RID& shader) {
    auto& cache = detail::shader_parameter_list_cache();
    const std::uint64_t id = shader.get_id();
    {
        const std::lock_guard lock(cache.mutex);
        if (const auto found = cache.lists.find(id); found != cache.lists.end()) return found->second;
    }
    godot::TypedArray<godot::Dictionary> list;
    {
        const render_sync::Scope sync(render_sync::Site::shader_parameter_list);
        list = rendering.get_shader_parameter_list(shader);
    }
    if (!list.is_empty()) {
        const std::lock_guard lock(cache.mutex);
        cache.lists.emplace(id, list);
    }
    return list;
}

// For a shader whose code someone else may have set again since it was last read.
inline void forget_shader_parameter_list(const godot::RID& shader) {
    auto& cache = detail::shader_parameter_list_cache();
    const std::lock_guard lock(cache.mutex);
    cache.lists.erase(shader.get_id());
}

} // namespace eawr::presentation::godot_backend
