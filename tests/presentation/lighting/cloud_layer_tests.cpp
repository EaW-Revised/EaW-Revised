// The map cloud layer (docs/behaviour/map-cloud-layer.md): the record's values, the effect files that read it, the
// coordinates and the shader text step. All effects and records below are invented; no game or mod data.
#include "../../support/check.hpp"

#include "eawr/presentation/lighting/cloud_layer.hpp"
#include "eawr/presentation/lighting/effect_inputs.hpp"

#include "cloud_layer_source.hpp"
#include "legacy/mesh_alpha_scroll.hpp"
#include "legacy/terrain_mesh.hpp"
#include "shader_adapter.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

namespace {

namespace assets = eawr::assets;
namespace lighting = eawr::presentation::lighting;
namespace backend = eawr::presentation::godot_backend;
namespace source = eawr::presentation::godot_backend::cloud_layer_source;
using eawr::presentation::RenderPass;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    local_checker.check(condition, message, std::cerr);
}

assets::RawField float_mini(const std::uint32_t id, const float value) {
    assets::RawField field;
    field.id = id;
    const auto raw = std::bit_cast<std::uint32_t>(value);
    for (unsigned index = 0; index < 4U; ++index) field.bytes.push_back(static_cast<std::byte>((raw >> (8U * index)) & 0xFFU));
    return field;
}

void record_values() {
    assets::EnvironmentDescriptor record;
    auto layer = lighting::environment_cloud_layer(record);
    expect(layer.texture == "W_Clouds00" && layer.scale == 500.0F && layer.speed == 30.0F && layer.heading_degrees == 0.0F,
           "a record without cloud minis keeps the defaults of R-WX-02");
    record.fields = {float_mini(0x2bU, 90.0F), float_mini(0x2dU, 800.0F), float_mini(0x2eU, 12.0F)};
    record.cloud_texture = "Overcast";
    layer = lighting::environment_cloud_layer(record);
    expect(layer.texture == "Overcast" && layer.scale == 800.0F && layer.speed == 12.0F && layer.heading_degrees == 90.0F,
           "authored values are read, with the wind's heading");
    record.cloud_texture = "";
    expect(lighting::environment_cloud_layer(record).texture.empty(), "an authored empty name stays empty");
}

// The texture coordinate of a ground point, without its whole repeats.
float repeat_at(const std::array<float, 4>& row, const float x, const float y) {
    const float value = row[0] * x + row[1] * y + row[3];
    return value - std::floor(value);
}
bool same_place(const float left, const float right) {
    const float apart = std::abs(left - right);
    return std::min(apart, 1.0F - apart) < 0.001F;
}

void coordinates() {
    lighting::CloudLayer layer{.texture = "Overcast", .scale = 400.0F, .speed = 20.0F, .heading_degrees = 0.0F};
    const auto start = lighting::cloud_coordinates(layer, 0.0F);
    expect(same_place(repeat_at(start.u, 100.0F, 70.0F), 0.25F) && same_place(repeat_at(start.v, 70.0F, 100.0F), 0.25F),
           "the texture repeats once per scale, from the map's origin (MCL-12)");
    expect(start.u[1] == 0.0F && start.u[2] == 0.0F && start.v[0] == 0.0F && start.v[2] == 0.0F,
           "u runs along X and v along Y; height does not matter");
    // 5 s at 20 units per second: what stood at x = 100 stands at x = 200.
    const auto east = lighting::cloud_coordinates(layer, 5.0F);
    expect(same_place(repeat_at(east.u, 200.0F, 0.0F), 0.25F) && same_place(repeat_at(east.v, 0.0F, 100.0F), 0.25F),
           "heading 0 carries the clouds towards +X");
    layer.heading_degrees = 90.0F;
    const auto north = lighting::cloud_coordinates(layer, 5.0F);
    expect(same_place(repeat_at(north.u, 100.0F, 0.0F), 0.25F) && same_place(repeat_at(north.v, 0.0F, 200.0F), 0.25F),
           "heading 90 carries them towards +Y");
    const auto late = lighting::cloud_coordinates(layer, 28800.0F);
    expect(late.u[3] >= 0.0F && late.u[3] <= 1.0F && late.v[3] >= 0.0F && late.v[3] <= 1.0F, "a late clock keeps small offsets");
    layer.scale = 0.0F;
    expect(lighting::cloud_coordinates(layer, 5.0F) == lighting::CloudCoordinates{}, "a layer without a size has no coordinates");
}

// MCL-11: a change of light gives the layer another size and velocity where it stands.
void change_keeps_the_place() {
    lighting::CloudLayer noon{.texture = "Overcast", .scale = 400.0F, .speed = 20.0F, .heading_degrees = 0.0F};
    const lighting::CloudLayer rain{.texture = "Storm", .scale = 400.0F, .speed = 60.0F, .heading_degrees = 90.0F};
    const auto changed = lighting::continued(rain, noon, 37.0F);
    const auto before = lighting::cloud_coordinates(noon, 37.0F);
    const auto after = lighting::cloud_coordinates(changed, 37.0F);
    expect(same_place(before.u[3], after.u[3]) && same_place(before.v[3], after.v[3]), "nothing jumps at the change");
    const auto later = lighting::cloud_coordinates(changed, 38.0F);
    expect(same_place(later.u[3], after.u[3]) && same_place(later.v[3], after.v[3] - 0.15F + 1.0F),
           "from there on the new velocity counts: 60 units a second towards +Y");
    const auto back = lighting::continued(noon, changed, 38.0F);
    const auto returned = lighting::cloud_coordinates(back, 38.0F);
    expect(same_place(returned.u[3], later.u[3]) && same_place(returned.v[3], later.v[3]), "a second change starts from the first one's place");
    expect(lighting::cloud_coordinates(lighting::continued(rain, noon, 0.0F), 5.0F) == lighting::cloud_coordinates(rain, 5.0F),
           "at second 0 there is nothing to carry over");
}

// An effect with one parameter of `semantic`, declared only, or also taken by a program or by its precomputation.
enum class Use { declared, program, preshader };
assets::EffectView effect_with(const std::string_view semantic, const Use use) {
    assets::EffectView effect;
    assets::EffectType type;
    type.semantic = semantic;
    effect.types.push_back(type);
    effect.values.emplace_back();
    effect.parameters.emplace_back();
    assets::EffectConstant constant;
    constant.parameter = 0U;
    assets::EffectProgram program;
    if (use == Use::program) program.constants.push_back(constant);
    if (use == Use::preshader) program.preshaders.emplace_back().inputs.push_back(constant);
    effect.programs.push_back(program);
    return effect;
}
bool reads(const std::string_view semantic, const Use use) {
    return lighting::effect_reads_clouds(effect_with(semantic, use));
}

// FOW-02 in docs/behaviour/land-fog-of-war-draw.md.
void fog_of_war_readers() {
    constexpr std::array<std::string_view, 2> inputs{"FOW_TEX_U", "FOW_TEX_V"};
    expect(!lighting::effect_takes_input(effect_with("FOW_TEX_U", Use::declared), inputs)
               && lighting::effect_takes_input(effect_with("FOW_TEX_V", Use::program), inputs)
               && lighting::effect_takes_input(effect_with("FOW_TEX_U", Use::preshader), inputs)
               && !lighting::effect_takes_input(effect_with("CLOUD_TEX_U", Use::program), inputs),
           "an effect reads the fog of war when a program or its precomputation takes the fog coordinates");
}

void effect_files_decide() {
    expect(!reads("CLOUD_TEX_U", Use::declared), "declaring the input is not reading it (every effect file declares it)");
    expect(reads("CLOUD_TEX_U", Use::program) && reads("CLOUD_TEX_V", Use::program), "a program that takes the coordinates reads the clouds");
    expect(reads("CLOUD_TEX_U", Use::preshader), "coordinates taken before the program count too");
    expect(!reads("FOW_TEX_U", Use::program), "other scene coordinates are not the clouds");
    expect(!lighting::EffectCloudReaders{}.reads("TerrainMeshBump.fx"), "without a layer nothing reads it");
}

std::size_t count(const std::string_view text, const std::string_view token) {
    std::size_t result = 0;
    for (std::size_t at = text.find(token); at != std::string_view::npos; at = text.find(token, at + 1)) ++result;
    return result;
}

void source_step() {
    namespace terrain = backend::legacy::terrain_mesh;
    namespace scroll = backend::legacy::mesh_alpha_scroll;
    for (const std::string_view adapter : {terrain::bump_shader(RenderPass::opaque), terrain::gloss_shader(RenderPass::opaque)}) {
        const auto text = source::clouded(adapter, source::Terms::lit_colour);
        expect(text && count(*text, "ALBEDO = eawr_stored_albedo(stored_rgb) * eawr_cloud_shadow();") == 1U
                   && count(*text, "eawr_cloud_position = ") == 1U,
               "a terrain mesh multiplies its whole lit colour (MCL-03)");
        expect(text && text->find("eawr_cloud_layer") == std::string::npos, "without the switch the clouds are always on");
        const auto fogged = text ? backend::derived_legacy_fog_variant(*text, true) : std::nullopt;
        expect(fogged && fogged->find("* eawr_cloud_shadow();") < fogged->find("ALBEDO *= eawr_fog_attenuation();"),
               "the fog of war follows the clouds (MCL-04)");
    }
    const auto alpha = source::clouded(scroll::lit_shader(RenderPass::transparent), scroll::lit_family.cloud_terms);
    expect(alpha && alpha->find("base.rgb *= eawr_cloud_shadow();") < alpha->find("vec3 stored_rgb = ")
               && count(*alpha, "eawr_cloud_shadow()") == 2U,
           "alpha scroll darkens the lit base colour and adds its highlight undarkened (MCL-08)");
    const std::string plain = "shader_type spatial;\nvoid fragment() {\n    ALBEDO = vec3(0.5);\n}\n";
    const auto switched = source::clouded(plain, source::Terms::lit_colour, true);
    expect(switched && count(*switched, "uniform float eawr_cloud_layer = 0.0;") == 1U
               && count(*switched, "if (eawr_cloud_layer < 0.5) return vec3(1.0);") == 1U
               && count(*switched, "void vertex() {") == 1U,
           "a switched source is off by default and gets the vertex stage it lacks");
    expect(switched && !source::clouded(*switched, source::Terms::lit_colour), "the step is not applied twice");
    const std::string own = "shader_type spatial;\nvec3 lit() { return clamp(vec3(2.0) * eawr_cloud_shadow(), 0.0, 1.0); }\nvoid fragment() {\n    ALBEDO = lit();\n}\n";
    const auto inside = source::clouded(own, source::Terms::own, true);
    expect(inside && count(*inside, "    ALBEDO = lit();\n") == 1U && count(*inside, "eawr_cloud_shadow()") == 2U
               && inside->find("vec3 eawr_cloud_shadow() {") < inside->find("vec3 lit()"),
           "a source that multiplies by the clouds itself gets only their function, above its own");
    expect(!source::clouded(plain, source::Terms::own), "a source that never reads the clouds does not get it");
    expect(!source::clouded(plain, source::Terms::none) && !source::clouded(plain, source::Terms::base_colour),
           "a source without the term is left alone");
}

} // namespace

int main() {
    record_values();
    coordinates();
    change_keeps_the_place();
    effect_files_decide();
    fog_of_war_readers();
    source_step();
    if (failures == 0) std::cout << "cloud layer contracts passed\n";
    return failures == 0 ? 0 : 1;
}
