#pragma once
// Engine-free (no Godot headers): the shader source of one particle plan.
#include "eawr/presentation/particles/render.hpp"

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace eawr::presentation::godot_backend {

// The program for a plan: the blend policy's base program, the depth-test flag, heat distortion amount, the map-fog block, and
// the base-level texture filter when plan.base_level_sampling is set, and wrapping texture coordinates when
// plan.repeat_sampling is set, and the depth band of plan.depth_scale (depth_band_source). Empty on a malformed program.
[[nodiscard]] std::string particle_program_source(const particles::EmitterRenderPlan& plan, bool fog, float heat_distortion_amount);

// Per backend. The heat amount is constant for the lifetime of the adapter.
// These are all the inputs to particle_program_source plus the validated pass.
// Texture names, priority, RIDs and residency remain per emitter.
class ParticleProgramCache final {
public:
    struct Entry {
        std::string program;
        std::optional<std::string> instanced;
    };

    // Called on the backend owner during allocation, never by a packing worker.
    // Failed builds are not published, so the next attempt gets its own diagnostic.
    template<class Build>
    [[nodiscard]] Entry* get(const particles::EmitterRenderPlan& plan, const bool fog, Build&& build) {
        const Key key{plan.blend, plan.phase, plan.depth_test, plan.base_level_sampling, plan.repeat_sampling,
            plan.nearest_mip_sampling, plan.depth_scale, fog};
        if (const auto found = entries_.find(key); found != entries_.end()) return &found->second;
        auto program = build();
        if (program.empty()) return nullptr;
        return &entries_.emplace(key, Entry{std::move(program), std::nullopt}).first->second;
    }

private:
    using Key = std::tuple<particles::Blend, particles::DrawPhase, bool, bool, bool, bool, float, bool>;
    std::map<Key, Entry> entries_;
};

} // namespace eawr::presentation::godot_backend
