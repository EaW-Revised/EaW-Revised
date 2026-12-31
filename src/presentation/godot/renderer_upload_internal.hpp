#pragma once
#include "renderer_internal.hpp"

namespace eawr::presentation::godot_backend {

[[nodiscard]] std::optional<std::string> binding_problem(const MaterialDescription& source,
    const std::vector<ReflectedUniform>& uniforms);

// SH-42 #13184: set ReflectedUniform::engine_supplied from the token stream, once at admission, so the cache can drop
// the tokens and a later binding check reads the stored flag. Call with the uniforms and tokens of the same shader.
void annotate_engine_supplied(std::vector<ReflectedUniform>& uniforms, const std::vector<std::string>& tokens);

// SH-42 #13184 verification: re-tokenise a cached shader's source (the cache key) and compare the stored
// engine_supplied flag against the old token-derived answer. Returns the number of uniforms that differ.
[[nodiscard]] std::size_t engine_supplied_mismatches(
    const std::string& source, const std::vector<ReflectedUniform>& uniforms);

} // namespace eawr::presentation::godot_backend
