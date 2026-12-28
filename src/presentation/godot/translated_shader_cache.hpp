#pragma once

#include "eawr/presentation/renderer.hpp"
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend::detail {
// At most one shortcut per admitted shader. A different owner goes through
// the full backend text lookup. The weak key lets a retired generation release
// its source while a campaign cache still holds the compiled shader.
template<class Shader>
class TranslatedShaderCache final {
public:
    using Handle = std::shared_ptr<const Shader>;
    void remember(const MaterialDescription& material, bool stored, const Handle& shader) {
        if (material.shared_program) entries_.emplace(material.shared_program, Entry{stored, shader});
    }
    [[nodiscard]] Handle find(const MaterialDescription& material, bool stored, std::string_view& shader_source) const {
        const auto found = entries_.find(material.shared_program);
        // Aliases can have the same owner but different addresses.
        if (found == entries_.end() || found->second.stored != stored
            || found->first.lock() != material.shared_program) return {};
        // Consumers of the selected source (including the shadow cutout check)
        // need the original text even on a hit that skips the compile probe.
        shader_source = material.program_text();
        return found->second.shader;
    }
private:
    struct Entry final { bool stored{}; Handle shader; };
    std::map<std::weak_ptr<const std::string>, Entry, std::owner_less<>> entries_;
};
} // namespace eawr::presentation::godot_backend::detail
