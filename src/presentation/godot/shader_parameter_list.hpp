#pragma once

#include "eawr/presentation/render_sync.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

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
    std::unordered_set<std::uint64_t> fog_declarations; // shaders whose text passed fog_declaration_problem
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

// What `check` finds wrong with the shader's text, as the engine holds it, or nullopt. Reading the text back waits for the
// render thread like the list above, and one shader serves many fog consumers, so a text that passed is not read again
// (#13250). A refusal is never kept: the next consumer reads the text and is refused for what it says then. This remembers one
// question, the declaration of the fog texture; a second one needs a set of its own.
template <class Check>
[[nodiscard]] std::optional<std::string> fog_declaration_problem(
    godot::RenderingServer& rendering, const godot::RID& shader, const Check& check) {
    auto& cache = detail::shader_parameter_list_cache();
    const std::uint64_t id = shader.get_id();
    {
        const std::lock_guard lock(cache.mutex);
        if (cache.fog_declarations.contains(id)) return std::nullopt;
    }
    std::optional<std::string> problem = check(rendering.shader_get_code(shader));
    if (!problem) {
        const std::lock_guard lock(cache.mutex);
        cache.fog_declarations.insert(id);
    }
    return problem;
}

// Everything kept about a shader. For one that is about to be freed, or whose code someone else may have set again since it
// was last read.
inline void forget_shader_parameter_list(const godot::RID& shader) {
    auto& cache = detail::shader_parameter_list_cache();
    const std::lock_guard lock(cache.mutex);
    cache.lists.erase(shader.get_id());
    cache.fog_declarations.erase(shader.get_id());
}

// While this lives, a shader that someone else owns is read. The owner may have set its code since an earlier read, so nothing
// older is used; and frees it without telling this adapter, so nothing is kept on any way out.
class ForeignShaderRead final {
public:
    explicit ForeignShaderRead(const godot::RID& shader) : shader_(shader) { forget_shader_parameter_list(shader_); }
    ~ForeignShaderRead() { forget_shader_parameter_list(shader_); }
    ForeignShaderRead(const ForeignShaderRead&) = delete;
    ForeignShaderRead& operator=(const ForeignShaderRead&) = delete;

private:
    godot::RID shader_;
};

} // namespace eawr::presentation::godot_backend
