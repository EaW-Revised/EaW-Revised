#pragma once

#include "eawr/presentation/particles/effect_variant.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

// Everything the emitter asset preparation reads of one ship. Two ships with equal recipes ask for the same assets, and
// asking a second time changes nothing (every asset is prepared once, at its first request).
struct EmitterAssetRecipe final {
    std::string model_path;
    std::string projectile_idle_animation;     // a model projectile's idle clip; empty for every other ship
    std::vector<std::string> effects;          // the resolved path of each model proxy, by proxy ordinal
    std::vector<std::string> hardpoint_models; // the attached models of the resolved hardpoints, in hardpoint order
    bool death_clone{};
    friend bool operator==(const EmitterAssetRecipe&, const EmitterAssetRecipe&) = default;
};

// The distinct recipes of a population, in the order of the first ship that has each: the preparation's requests, and so
// its prewarm order, are those of a walk over every ship. Holds copies only, so it can be read on another thread while the
// population is composed. Engine-free.
class EmitterAssetInputs final {
public:
    // WBS-05. Preserve the proxy ordinal used to bind EnhancedMesh emitters, even
    // when an earlier proxy belongs to a different stage or has no resolved file.
    void add_damage(const scene::Placement& placement, const std::set<std::uint32_t>& alternates) {
        scene::Placement selected;
        for (std::size_t i = 0; i < placement.effects.size(); ++i) {
            const auto& effect = placement.effects[i];
            // The live land planner supplies an ALT selection and no LOD.
            const auto tags = particles::parse_effect_tags(effect.proxy_name);
            if (tags.malformed || tags.lod || !tags.alt || !alternates.contains(*tags.alt) || effect.resolved.empty())
                continue;
            if (selected.effects.empty()) selected.effects.resize(placement.effects.size());
            selected.effects[i].resolved = effect.resolved;
        }
        if (selected.effects.empty()) return;
        selected.model_path = placement.model_path;
        partial_ = true;
        add(selected, {}, false, false);
    }

    void add(const scene::Placement& placement, const std::span<const scene::HardpointAttachment> hardpoints,
             const bool death_clone, const bool projectile_idle) {
        const std::string_view idle = projectile_idle ? std::string_view(placement.idle_animation) : std::string_view{};
        const auto attached = [](const scene::HardpointAttachment& hardpoint) {
            return hardpoint.resolved && !hardpoint.model.empty();
        };
        // A death clone's preparation reads its own model's proxies only.
        const auto mounts = death_clone ? std::span<const scene::HardpointAttachment>{} : hardpoints;
        auto& known = by_model_[placement.model_path];
        for (const std::size_t index : known) {
            const EmitterAssetRecipe& recipe = recipes_[index];
            if (recipe.death_clone != death_clone || recipe.projectile_idle_animation != idle
                || !std::equal(recipe.effects.begin(), recipe.effects.end(), placement.effects.begin(), placement.effects.end(),
                               [](const std::string& path, const scene::AttachedEffect& effect) { return path == effect.resolved; })) {
                continue;
            }
            auto model = recipe.hardpoint_models.begin();
            const bool same = std::all_of(mounts.begin(), mounts.end(), [&](const scene::HardpointAttachment& hardpoint) {
                if (!attached(hardpoint)) return true;
                return model != recipe.hardpoint_models.end() && *model++ == hardpoint.model;
            });
            if (same && model == recipe.hardpoint_models.end()) return;
        }
        EmitterAssetRecipe recipe{placement.model_path, std::string(idle), {}, {}, death_clone};
        recipe.effects.reserve(placement.effects.size());
        for (const auto& effect : placement.effects) recipe.effects.push_back(effect.resolved);
        for (const auto& hardpoint : mounts) {
            if (attached(hardpoint)) recipe.hardpoint_models.push_back(hardpoint.model);
        }
        known.push_back(recipes_.size());
        recipes_.push_back(std::move(recipe));
    }

    [[nodiscard]] std::span<const EmitterAssetRecipe> recipes() const noexcept { return recipes_; }
    [[nodiscard]] bool partial() const noexcept { return partial_; }
    friend bool operator==(const EmitterAssetInputs& left, const EmitterAssetInputs& right) {
        return left.partial_ == right.partial_ && left.recipes_ == right.recipes_;
    }

private:
    bool partial_{};
    std::vector<EmitterAssetRecipe> recipes_;
    std::map<std::string, std::vector<std::size_t>, std::less<>> by_model_;
};

// Whether a live session's emitter assets are prepared beside the compose of its ships instead of after it. The result is
// the same either way. On the Separate render thread, as the texture read-ahead, and not for the menu's demo battle (its
// load has its own order of work). The user argument `--eawr-emitters-ahead off|on` turns it off for an A/B run.
[[nodiscard]] inline bool choose_emitters_ahead(const bool separate_render_thread, const bool attract,
                                                const std::span<const std::string> user_args) {
    bool enabled = separate_render_thread;
    for (std::size_t i = 0; i + 1 < user_args.size(); ++i) {
        if (user_args[i] == "--eawr-emitters-ahead") enabled = separate_render_thread && user_args[i + 1] != "off";
    }
    return enabled && !attract;
}

} // namespace eawr::presentation::godot_backend
