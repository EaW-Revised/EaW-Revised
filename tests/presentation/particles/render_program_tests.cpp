#include "render_test_support.hpp"
#include "particle_program.hpp"
#include "particle_upload.hpp"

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

void test_particle_program_cache() {
    using namespace eawr::presentation::godot_backend;
    ParticleProgramCache cache;
    particles::EmitterRenderPlan plan;
    plan.blend = particles::Blend::additive;
    expect(!cache.get(plan, false, [] { return std::string{}; }), "a refused program does not enter the cache");
    std::size_t builds = 0;
    for (const auto blend : {particles::Blend::additive, particles::Blend::alpha, particles::Blend::modulate,
            particles::Blend::opaque, particles::Blend::heat_distortion, particles::Blend::bump_alpha}) {
        for (const auto phase : {particles::DrawPhase::opaque, particles::DrawPhase::transparent, particles::DrawPhase::heat}) {
            for (const bool depth : {false, true}) for (const bool base : {false, true}) for (const bool repeat : {false, true})
                for (const bool fog : {false, true}) {
                plan.blend = blend;
                plan.phase = phase;
                plan.depth_test = depth;
                plan.base_level_sampling = base;
                plan.repeat_sampling = repeat;
                if (plan.blend == particles::Blend::additive)
                    expect((count(particle_program_source(plan, fog, 0.01F), "repeat_enable") == 1) == repeat,
                        "only a repeating plan wraps the particle texture");
                plan.texture = "first.tga";
                const auto source = particle_program_source(plan, fog, 0.01F);
                const auto create = [&] { ++builds; return source; };
                const auto* entry = cache.get(plan, fog, create);
                expect(entry && entry->program == source && !entry->instanced, "each policy caches its exact source");
                plan.texture = "other.tga";
                ++plan.order_in_phase;
                expect(cache.get(plan, fog, create) == entry && source == particle_program_source(plan, fog, 0.01F),
                    "texture and priority changes leave the program unchanged");
            }
        }
    }
    expect(builds == 6U * 3U * 16U, "build once per blend, pass, depth, sampling, addressing and fog combination");
    particles::EmitterRenderPlan beam;
    beam.blend = particles::Blend::additive;
    const auto create = [&] { return particle_program_source(beam, false, 0.01F); };
    const auto* ordinary = cache.get(beam, false, create);
    beam.nearest_mip_sampling = true;
    const auto* pill = cache.get(beam, false, create);
    expect(ordinary && pill && pill != ordinary && pill->program.find("round(textureQueryLod") != std::string::npos
        && ordinary->program.find("textureQueryLod") == std::string::npos, "beam sampling has its own additive program");
    // BP-75: the haze round a planet takes the planet's depth band. The factor goes on the clip position, never on DEPTH.
    for (const auto blend : {particles::Blend::additive, particles::Blend::alpha, particles::Blend::modulate, particles::Blend::opaque,
            particles::Blend::heat_distortion, particles::Blend::bump_alpha}) {
        for (const bool fog : {false, true}) {
            particles::EmitterRenderPlan haze;
            haze.blend = blend;
            const auto own = [&] { return particle_program_source(haze, fog, 0.01F); };
            const auto* real = cache.get(haze, fog, own);
            haze.depth_scale = 1.0e-12F;
            const auto* banded = cache.get(haze, fog, own);
            expect(real && banded && banded != real && count(real->program, "POSITION") == 0
                && count(banded->program, "POSITION.z *= 1.0e-12;") == 1 && count(banded->program, "void vertex()") == 1
                && count(banded->program, "DEPTH =") == 0, "an effect of the background has a program of its own that scales the depth");
        }
    }
    particles::SystemDefinition haze_system;
    haze_system.emitters.push_back(drawable_emitter());
    expect(particles::plan_system(haze_system).front().depth_scale == 1.0F, "an effect keeps its real depth");
    haze_system.depth_scale = 1.0e-12F;
    expect(particles::plan_system(haze_system).front().depth_scale == 1.0e-12F, "unless its owner says otherwise");
    particles::EmitterRenderPlan bump;
    bump.blend = particles::Blend::bump_alpha;
    const auto bump_source = particle_program_source(bump, false, 0.01F);
    expect(count(bump_source, "uintBitsToFloat(0x1e3ce508u)") == 1 && count(bump_source, "1e-20)") == 0,
        "the bump program's guard against a zero tangent is bits, because a decimal this small reaches the card as zero");
}

void test_collapsed_opaque_quad() {
    using eawr::presentation::godot_backend::detail::ParticleQuadState;
    using eawr::presentation::godot_backend::detail::collapsed_opaque_quad;
    auto emitter = drawable_emitter();
    emitter.blend_mode = 0;
    const auto plan = particles::plan_emitter(emitter, 0);
    const auto program = particle_program_source(plan, false, 0.01F);
    expect(plan.drawable && plan.blend == particles::Blend::opaque && !program.empty()
        && program.find("void vertex") == std::string::npos, "scalar opaque quads have no vertex expansion");
    const auto build = [&](const float size) {
        std::array<particles::Particle, 1> live{};
        auto& p = live.front();
        p.emitter_index = 0;
        p.draw_eligible = true;
        p.position = {14, 23, 30};
        p.color = {1, 1, 1, 0};
        p.texcoords = {0, 0, 1, 1};
        p.size = size;
        p.rotation = 0.3F;
        particles::VertexStream stream;
        particles::build_stream(plan, live, test_camera(), stream);
        return stream;
    };
    const auto point = build(0);
    const auto sprite = build(1);
    expect(point.has_geometry() && collapsed_opaque_quad(plan, point),
        "a point still supplies a complete stream for registry admission");
    if (point.vertices.size() != 4 || point.indices.size() != 6) return;
    expect(!collapsed_opaque_quad(plan, sprite), "zero alpha cannot suppress an opaque sprite");
    auto changed = point;
    auto& x = changed.vertices.back().position.x;
    x = std::nextafter(x, 100.0F);
    expect(!collapsed_opaque_quad(plan, changed), "one ULP of geometry survives even with stale point bounds");
    changed = point;
    changed.indices.back() = 4;
    expect(!collapsed_opaque_quad(plan, changed), "noncanonical indices use the normal path");
    changed = point;
    changed.quads = 2;
    expect(!collapsed_opaque_quad(plan, changed), "only a single quad qualifies");
    auto other = plan;
    other.blend = particles::Blend::alpha;
    expect(!collapsed_opaque_quad(other, point), "alpha geometry keeps its ordinary draw");
    other = plan;
    other.kite_geometry = true;
    expect(!collapsed_opaque_quad(other, point), "kite geometry keeps its ordinary draw");

    ParticleQuadState state;
    expect(!state.prepare(plan, point, false), "a dormant emitter restores normally");
    state.activate(plan, program, true, false);
    expect(!state.prepare(plan, point, false), "fog callback owners keep the stream");
    state.activate(plan, program, false, true);
    expect(!state.prepare(plan, point, false), "diagnostic draws keep the stream");
    state.activate(plan, particle_program_source(plan, true, 0.01F), false, false);
    expect(!state.prepare(plan, point, false), "a vertex stage rules out the shortcut");
    state.activate(plan, program, false, false);
    expect(!state.prepare(plan, point, true), "batch census keeps the stream");
    expect(state.prepare(plan, point, false) && state.visible(true), "preparation alone never hides the previous draw");
    expect(!state.prepare(plan, sprite, false) && !state.commit_and_check_resume() && state.visible(true),
        "a superseded point preparation has no effect on a committed sprite");
    for (int i = 0; i < 2; ++i) {
        expect(state.prepare(plan, point, false) && !state.commit_and_check_resume()
            && state.collapsed() && !state.visible(true), "a point hides old geometry even after culling re-entry");
    }
    expect(!state.prepare(plan, sprite, false) && !state.visible(true), "old geometry stays hidden until commit");
    expect(state.commit_and_check_resume() && state.visible(true) && !state.visible(false),
        "the first real upload restores visibility only when requested");
}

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
