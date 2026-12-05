#include "render_test_support.hpp"
#include "particle_program.hpp"

#include <string>

// The galaxy backdrop's kite sprites sample the particle texture's base level; tactical kites and every other plan keep the
// mip chain (docs/rendering.md "Kite sprite sampling"). The programs come from the adapter's own function.
namespace particle_render_contracts {
namespace {

using eawr::presentation::godot_backend::particle_program_source;

std::size_t count(const std::string& text, const std::string& needle) {
    std::size_t total = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++total;
    return total;
}

std::string program_of(const particles::EmitterDefinition& emitter, const bool backdrop, const bool fog = false) {
    particles::SystemDefinition system;
    system.base_level_sampling = backdrop;
    system.emitters.push_back(emitter);
    const auto plans = particles::plan_system(system);
    expect(plans.size() == 1 && plans[0].drawable, "program fixture plan is drawable");
    return plans.empty() ? std::string{} : particle_program_source(plans[0], fog, 0.01F);
}

particles::EmitterDefinition kite(const std::uint32_t blend) {
    auto emitter = drawable_emitter();
    emitter.renderer_id = 52; emitter.blend_mode = blend; emitter.tail_size = 3;
    if (blend == 11) emitter.normal_texture = "p_synthetic_normal.tga";
    return emitter;
}

} // namespace

void test_kite_program_sampling() {
    for (const std::uint32_t blend : {0U, 1U, 2U, 3U, 11U}) {
        const std::string tactical = program_of(kite(blend), false);
        const std::string comet = program_of(kite(blend), true);
        expect(!tactical.empty() && !comet.empty(), "kite programs build");
        expect(count(tactical, "filter_linear_mipmap") >= 1, "a tactical kite keeps the mip filter");
        expect(count(comet, "filter_linear_mipmap") == 0, "a backdrop kite has no mip filter");
        expect(count(comet, "filter_linear") == count(tactical, "filter_linear_mipmap")
                   && count(tactical, "filter_linear") == count(tactical, "filter_linear_mipmap"),
            "the backdrop kite swaps exactly the mip filters");
        // Fog adds a nearest-filtered grid sampler: the swap never touches it.
        const std::string fogged = program_of(kite(blend), true, true);
        expect(count(fogged, "filter_linear_mipmap") == 0 && count(fogged, "filter_nearest") == 1, "the fog block is untouched");
    }
    // Only a backdrop KITE leaves the chain: a billboard of a backdrop system keeps it.
    const std::string billboard = program_of(drawable_emitter(), true);
    expect(count(billboard, "filter_linear_mipmap") >= 1, "a non-kite plan of a backdrop system keeps the mip filter");
    // The heat kite (PS-54) keeps its geometry flag but is not a backdrop kite when the system is not a backdrop.
    auto heat = drawable_emitter(); heat.renderer_id = 38; heat.blend_mode = 1; heat.kite_sprite = true;
    expect(!program_of(heat, false).empty(), "heat kite program builds");
}

} // namespace particle_render_contracts
