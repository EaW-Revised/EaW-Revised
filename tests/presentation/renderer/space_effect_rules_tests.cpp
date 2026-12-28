#include "../../support/check.hpp"
#include "battle_effect_rules.hpp"
#include "space_populate_internal.hpp"
#include "unit_emitter_types.hpp"

#include <array>
#include <cmath>

namespace {
using namespace eawr::presentation::godot_backend;
using namespace eawr::presentation::godot_backend::battle_effects_detail;
using eawr::testing::require;
namespace space = eawr::presentation::space;

void explosion_frames() {
    // Roll sends +Y to +Z, then yaw sends +X to +Y and the rolled +Z to +X.
    const auto death = death_frame({11.125, -7.5, 23.0}, 90.0, 90.0, 0.0);
    require(death.position == space::Vec3d{11.125, -7.5, 23.0} && death.basis.x.y == 1.0F
            && death.basis.y.z == 1.0F && death.basis.z.x == 1.0F,
            "BP-C5 / BP-14: death keeps the last hull position and facing");
    require(death.hardpoint({2, -3, 5}) == space::Vec3d{16.125, -5.5, 20.0},
            "BP-C8 / BP-15: the weapon explosion uses the banked combat point");
    const auto pitched = death_frame({1, 2, 3}, 0, 0, 90);
    require(pitched.hardpoint({4, 2, 1}) == space::Vec3d{2, 4, -1},
            "BP-15: the particle follows the hull pitch");
}

void particle_lifetime() {
    eawr::data::EffectiveObject object;
    require(particle_lifetime_frames(object) == 0, "BP-16: absent lifetime");
    auto& field = object.values.emplace_back().value;
    field.name = "Particle_Lifetime_Frames";
    for (const auto frames : {7U, 41U}) {
        field.raw_text = " " + std::to_string(frames) + " ";
        const auto lifetime = particle_lifetime_frames(object);
        require(lifetime == frames, "BP-C5 / BP-16: the particle type supplies the lifetime");
        require(!should_detach(frames - 1, lifetime, false) && should_detach(frames, lifetime, false)
                && should_detach(frames + 2, lifetime, false) && !should_detach(frames + 2, lifetime, true),
                "BP-16: detach once at the lifetime, including a step crossing the boundary");
    }
    field.raw_text = "-2";
    require(particle_lifetime_frames(object) == 0, "BP-16: negative input cannot wrap");
}

void impacts() {
    // A plane at model Y = 2 lies at world X = -2 after the model quarter turn.
    const auto mesh = space::make_shield_collision_mesh({{{-5, 2, -5}, {5, 2, -5}, {0, 2, 5}}});
    const space::Vec3d flight{6, 0, -3};
    const auto hit = space::shield_flight_hit(mesh, {}, {-6, 0, 2}, flight, 8);
    require(hit && hit->hit.contact == space::Vec3d{-2, 0, 0},
            "BP-C3: shield absorb at first contact, before the aim point");
    const auto axes = space::shield_hit_axes(space::shield_hit_direction(flight), true);
    require(std::abs(axes.z[0] + 2.0 / std::sqrt(5.0)) < 1e-6
            && std::abs(axes.z[2] - 1.0 / std::sqrt(5.0)) < 1e-6 && std::abs(axes.y[2]) < 1e-6,
            "BP-C6: station hit faces the shooter with horizontal local Y");
    require(!use_reduced_impact(0, "reduced")
            && use_reduced_impact(eawr::sim::tactical::hit_outcome_armor_reduced, "reduced")
            && !use_reduced_impact(eawr::sim::tactical::hit_outcome_armor_reduced, ""),
            "BP-C4: ordinary hull contact uses detonation unless reduced armour has its own effect");
}

void engine_proxies() {
    using namespace eawr::presentation::godot_backend::unit_emitters_detail;
    require(engine_emitter("Pe_drive") && !suppress_engine("Pe_drive", true, false),
            "BP-C7: admit the online engine proxy");
    require(suppress_engine("Pe_drive", false, false) && !suppress_engine("damage", false, false),
            "BP-C9: offline engines stop without suppressing damage emitters");
    require(!hidden_at_creation("pe_small") && !hidden_at_creation("PE_large")
            && hidden_at_creation("Pte_drive") && !engine_emitter("Pte_drive"),
            "BP-C10: admit both normal engines and keep turbo hidden at creation");
}

void space_shadows() {
    using Filter = GodotRenderer::ShadowFilter;
    for (const auto profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        const auto state = space_shadow_settings(profile, space_shadow_reach(profile, 0, 12000));
        const bool retail = profile == RenderProfile::retail;
        require(state.shadow_layout == GodotRenderer::ShadowLayout::parallel_4_splits && state.shadow_blend_splits
                && state.shadow_max_distance == 8192, "Space uses four blended splits out to 8192");
        require(state.shadow_split_offsets == (retail ? std::array{0.0625F, 0.125F, 0.25F}
                                                      : std::array{0.03125F, 0.09375F, 0.25F}),
                "Space halves the profile split offsets");
        require(state.shadow_atlas_size == (retail ? 4096 : 8192)
                && state.shadow_filter == (retail ? Filter::soft_medium : Filter::soft_high),
                "Space atlas and PCF filter follow the profile");
        require(state.shadow_blur == 1.0F && state.shadow_bias == 0.05F && state.shadow_normal_bias == 5.0F,
                "Nonzero blur enables filtering and the small depth bias");
        require(space_shadow_reach(profile, 0, 5000) == 5000 && space_shadow_reach(profile, 100, 5000) == 110,
                "The far plane clips tactical reach and the debug view fits its ship");
    }
}
} // namespace

int main() {
    explosion_frames();
    particle_lifetime();
    impacts();
    engine_proxies();
    space_shadows();
}
