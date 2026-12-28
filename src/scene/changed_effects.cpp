#include "eawr/scene/changed_effects.hpp"

#include "eawr/scene/checked_effects.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace eawr::scene {

std::vector<ChangedEffect> changed_effects(const vfs::Vfs& filesystem, const ShaderAudit& audit,
                                           const std::span<const std::string> stock_layers) {
    std::map<std::string, ChangedEffect> used; // the effect file's path -> its uses over every layer and spelling
    for (const ShaderAuditRouteEntry& entry : audit.routes) {
        const std::string* const name = &entry.use.shader;
        auto mounted = own_shader_effects(filesystem, std::span(name, 1U));
        if (mounted.empty() || !mounted.front().file) continue;
        const vfs::AssetRecord& file = *mounted.front().file;
        if (std::find(stock_layers.begin(), stock_layers.end(), file.layer_id) != stock_layers.end()) continue;
        ChangedEffect& effect = used[file.canonical_path];
        if (effect.shader.empty()) {
            effect.shader = entry.use.shader;
            effect.layer = file.layer_id;
            effect.file = file.canonical_path;
            effect.example_model = entry.use.example_model;
        }
        effect.meshes += entry.use.meshes;
    }
    std::vector<ChangedEffect> result;
    for (auto& [path, effect] : used) {
        const auto file = filesystem.stat(path);
        const auto version = file ? read_effect_version(filesystem, file.value()) : std::nullopt;
        if (version && find_checked_effect(effect.shader, version->content)) continue;
        if (version) effect.fingerprint = assets::to_hex(version->content);
        result.push_back(std::move(effect));
    }
    std::stable_sort(result.begin(), result.end(),
        [](const ChangedEffect& a, const ChangedEffect& b) { return a.meshes > b.meshes; });
    return result;
}

std::vector<core::LoadNote> changed_effect_notes(const std::span<const ChangedEffect> effects, const TranslationPolicy policy) {
    const bool standard = policy == TranslationPolicy::off;
    std::vector<core::LoadNote> notes;
    for (const ChangedEffect& effect : effects) {
        core::LoadNote note;
        note.code = std::string(changed_effect_code);
        note.classification = core::LoadCategory::unknown_degrade;
        note.layer.mod_id = effect.layer;
        note.file = effect.file;
        note.object = effect.shader;
        note.tag = "shader";
        note.authored_value = effect.fingerprint.empty() ? "a file that cannot be read" : "version " + effect.fingerprint;
        note.action = core::LoadAction::accepted;
        note.effective_value = (standard ? "drawn with the standard shader: " : "drawn from the mod's file where it can be translated: ")
            + std::to_string(effect.meshes) + " visible mesh layers";
        note.phase = core::LoadPhase::load;
        note.message = "The mod has its own version of the shader " + effect.shader + ", which the standard one was not checked against. "
            + (standard ? "The models that use it are drawn with the standard one, so they can look different from what the mod intends."
                        : "The models that use it are drawn with the mod's version; a part it cannot be used for gets the standard one.")
            + " First model: " + effect.example_model;
        notes.push_back(std::move(note));
    }
    return notes;
}

} // namespace eawr::scene
