// Distance fog contracts (R-DEC-08, R-FOG-01..05 and case C-08 of docs/behaviour/p1-effective-environment.md).

#include "eawr/presentation/lighting/distance_fog.hpp"

#include "distance_fog_source.hpp"
#include "legacy/mesh_additive_reflection.hpp"
#include "shader_adapter.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace eawr::presentation::lighting;

int failures = 0;

void expect(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

[[nodiscard]] bool near_value(const float a, const float b, const float tolerance = 1e-5F) {
    return std::fabs(a - b) <= tolerance;
}

std::vector<std::byte> floats(const std::vector<float>& values) {
    std::vector<std::byte> bytes(values.size() * 4U);
    for (std::size_t i = 0; i < values.size(); ++i) std::memcpy(bytes.data() + i * 4U, &values[i], 4U);
    return bytes;
}

struct Record final {
    std::vector<std::vector<std::byte>> storage;
    std::vector<RawField> fields;
    void add(const std::uint32_t id, std::vector<std::byte> bytes) {
        storage.push_back(std::move(bytes));
        fields.push_back({id, std::span<const std::byte>(storage.back())});
        // Re-point every span: the vector may have moved.
        for (std::size_t i = 0; i < fields.size(); ++i) fields[i].bytes = std::span<const std::byte>(storage[i]);
    }
};

void value_contracts() {
    DistanceFog fog;
    fog.enabled = true;
    fog.start_distance = 400.0F;
    fog.end_distance = 2400.0F;
    const FogVals vals = fog_vals(fog);
    expect(near_value(vals.x, -0.0005F) && near_value(vals.y, 1.2F), "case C-08: FOG_VALS = (-0.0005, 1.2)");
    expect(near_value(fog_factor(vals, 400.0F), 1.0F), "factor 1 at the start distance");
    expect(near_value(fog_factor(vals, 1400.0F), 0.5F), "factor 0.5 midway");
    expect(near_value(fog_factor(vals, 2400.0F), 0.0F), "factor 0 at the end distance");
    expect(fog_factor(vals, 100.0F) == 1.0F && fog_factor(vals, 9000.0F) == 0.0F, "the factor saturates on both sides");

    fog.enabled = false;
    expect(fog_vals(fog) == FogVals{} && fog_factor(fog_vals(fog), 1.0e6F) == 1.0F, "disabled fog is the neutral constants");
    fog.enabled = true;
    fog.start_distance = fog.end_distance;
    expect(fog_vals(fog) == FogVals{}, "an empty range (unverified in retail) draws no fog");

    fog = DistanceFog{true, {0.8F, 0.9F, 1.0F}, 100.0F, 300.0F};
    const auto none = fogged_color({0.1F, 0.2F, 0.3F}, fog, 50.0F);
    expect(near_value(none[0], 0.1F) && near_value(none[1], 0.2F) && near_value(none[2], 0.3F), "inside the start the colour is unchanged");
    const auto half = fogged_color({0.0F, 0.0F, 0.0F}, fog, 200.0F);
    expect(near_value(half[0], 0.4F) && near_value(half[2], 0.5F), "midway the colour is half way to the fog colour");
    const auto full = fogged_color({0.0F, 0.0F, 0.0F}, fog, 5000.0F);
    expect(near_value(full[0], 0.8F) && near_value(full[1], 0.9F) && near_value(full[2], 1.0F), "beyond the end it is the fog colour");
}

// R-FOG-10: what an effect gets. The range alone decides, never the switch.
void effect_contracts() {
    const auto near_of = [](const FogVals& vals) { return (1.0F - vals.y) / vals.x; };
    const auto end_of = [](const FogVals& vals) { return -vals.y / vals.x; };
    DistanceFog fog{true, {0.5F, 0.5F, 0.5F}, 400.0F, 2400.0F};
    const FogVals on = effect_fog_vals(fog);
    expect(on == fog_vals(fog), "with the fog on an effect gets the pair our own shaders get");
    fog.enabled = false;
    expect(effect_fog_vals(fog) == on, "turning the fog off does not change the pair of an effect");
    expect(fog_vals(fog) == FogVals{} && fog_globals(fog).enabled == 0.0F, "our own shaders still get no fog, and the switch is off");
    const FogVals unset = effect_fog_vals(std::nullopt);
    expect(near_value(near_of(unset), 10000.0F, 0.1F) && near_value(end_of(unset), 15000.0F, 0.1F), "without an environment the range is 10000 to 15000");
    const float infinite = std::numeric_limits<float>::infinity();
    for (const auto& [start, end] : {std::pair{700.0F, 700.0F}, std::pair{900.0F, 700.0F}, std::pair{0.0F, 0.0F}, std::pair{0.0F, infinite},
             std::pair{-infinite, 700.0F}, std::pair{std::numeric_limits<float>::quiet_NaN(), 700.0F}, std::pair{0.0F, std::numeric_limits<float>::denorm_min()}}) {
        const DistanceFog unusable{true, {0.5F, 0.5F, 0.5F}, start, end};
        expect(effect_fog_vals(unusable) == unset, "a range without a usable length gives an effect the unset range");
        expect(fog_globals(unusable) == FogGlobals{}, "and draws no fog");
    }
}

void decode_contracts() {
    Record record;
    record.add(fog_color_field_id, floats({0.5F, 0.6F, 0.7F}));
    record.add(fog_enabled_field_id, {std::byte{1}});
    record.add(fog_start_field_id, floats({400.0F}));
    record.add(fog_end_field_id, floats({2400.0F}));
    auto fog = distance_fog(record.fields);
    expect(fog && fog->enabled && near_value(fog->start_distance, 400.0F) && near_value(fog->end_distance, 2400.0F)
               && near_value(fog->color[0], 0.5F) && near_value(fog->color[2], 0.7F),
           "a full record decodes");

    Record defaults;
    fog = distance_fog(defaults.fields);
    expect(fog && !fog->enabled && near_value(fog->start_distance, 1000.0F) && near_value(fog->end_distance, 10000.0F)
               && near_value(fog->color[0], 1.0F),
           "an empty record has the defaults: off, 1000 to 10000, white (R-DEC-07)");

    Record capped;
    capped.add(fog_enabled_field_id, {std::byte{1}});
    capped.add(fog_start_field_id, floats({25000.0F}));
    capped.add(fog_end_field_id, floats({12000.0F}));
    fog = distance_fog(capped.fields);
    expect(fog && near_value(fog->start_distance, 10000.0F) && near_value(fog->end_distance, 12000.0F),
           "start is capped at 10000 and the end is never below it (R-DEC-08)");

    Record repeated;
    repeated.add(fog_start_field_id, floats({100.0F}));
    repeated.add(fog_start_field_id, floats({200.0F}));
    repeated.add(fog_start_field_id, std::vector<std::byte>(2, std::byte{0})); // short: ignored, keeps 200
    fog = distance_fog(repeated.fields);
    expect(fog && near_value(fog->start_distance, 200.0F), "the last valid occurrence wins; a short scalar keeps the previous value (R-DEC-02, R-DEC-04)");

    Record bad_color;
    bad_color.add(fog_color_field_id, floats({0.5F, 0.5F}));
    expect(!distance_fog(bad_color.fields), "a short colour makes the record unreadable");
    Record nan_color;
    nan_color.add(fog_color_field_id, floats({0.5F, std::nanf(""), 0.5F}));
    expect(!distance_fog(nan_color.fields), "a non-finite colour makes the record unreadable");
}

void program_contracts() {
    expect(program_fades_to_fog("MeshGloss.fx") && program_fades_to_fog("meshgloss.fxo") && program_fades_to_fog("data/art/shaders/BatchMeshGloss.fx"),
           "the opaque gloss programs are fogged, whatever the spelling");
    expect(program_fades_to_fog("RSkinGloss.fx") && program_fades_to_fog("Planet.fx"), "skinned gloss and the planet are fogged");
    expect(program_fades_to_fog("MeshBumpSpecColorize.fx"), "the specular-map colorize effect computes the fog factor (CEM-26)");
    expect(program_fades_to_fog("MeshBumpAlphaColorize.fx") && program_fades_to_fog("FSAMeshGlow.fxo"),
           "the mod-shipped alpha-map and constant-glow effects compute the fog factor (CEM-27, CEM-28)");
    for (const char* name : {"MeshGlow.fx", "MeshBumpLight.fx", "MeshBumpReflectColorize1.fx", "MeshBumpSpecGlowColorize.fx", "MeshShieldFarseer.fxo",
             "Planet_Shim_Closeup.fx", "MeshAlphaScrollLit.fx", "MeshGlowBrightness.fx", "MeshAlphaLit.fx"})
        expect(program_fades_to_fog(name), std::string(name) + " computes the fog factor");
    expect(fog_program_key("MeshAlphaScrollLit.fx") == "meshalphascroll" && fog_program_key("MeshGlowBrightness.fx") == "meshglow"
               && fog_program_key("MeshAlphaLit.fx") == "meshalpha", "a project label stands for the file it was chosen from");
    expect(program_fades_to_fog("MeshAdditiveReflection.fx"), "the additive reflection computes the fog factor (CEM-29)");
    expect(program_fades_to_fog("TerrainRenderBump.fx") && program_fades_to_fog("TerrainFogOfWar.fx")
               && program_fades_to_fog("TerrainWater.fx"),
           "the land ground, its fog-of-war pass and the land water compute the fog factor (R-FOG-09)");
    expect(!program_fades_to_fog("MeshAdditive.fx") && !program_fades_to_fog("MeshShield.fx") && !program_fades_to_fog("Skydome.fx")
               && !program_fades_to_fog("Nebula.fx"),
           "plain additive, shield, sky and nebula (NBE-07) programs write a constant fog output and stay unfogged");
    expect(!program_fades_to_fog("") && !program_fades_to_fog("Unknown.fx"), "unknown names are unfogged");
}

void source_contracts() {
    namespace source = eawr::presentation::godot_backend::distance_fog_source;
    using eawr::presentation::godot_backend::meshgloss_shader_alpha;
    using eawr::presentation::godot_backend::meshgloss_shader_opaque;
    const auto opaque = source::fogged(meshgloss_shader_opaque);
    expect(opaque.has_value(), "the opaque MeshGloss adapter can be fogged");
    if (opaque) {
        const std::string& text = *opaque;
        expect(text.find("global uniform vec2 eawr_distance_fog_vals;") != std::string::npos
                   && text.find("global uniform vec3 eawr_distance_fog_color;") != std::string::npos
                   && text.find("varying vec3 eawr_distance_fog_view;") != std::string::npos,
               "the shared constants and the view-space position are declared");
        const auto vertex_end = text.find("void fragment()");
        const auto view = text.find("eawr_distance_fog_view = vec3(abs(PROJECTION_MATRIX[0][0])");
        expect(view != std::string::npos && view < vertex_end, "the view-space position is written in the vertex stage");
        const auto factor = text.find("float eawr_distance_fog_factor = clamp(");
        expect(factor != std::string::npos && factor > vertex_end, "the factor is computed per pixel in the fragment stage");
        const auto blend = text.rfind("ALBEDO = mix(eawr_distance_fog_color, ALBEDO, eawr_distance_fog_factor);");
        const auto last_brace = text.rfind('}');
        expect(blend != std::string::npos && blend < last_brace && text.find("ALBEDO = clamp(2.0 * eawr_vertex_diffuse.rgb") < blend,
               "the blend is the last statement of the fragment stage, after the adapter's own ALBEDO write");
        expect(!source::fogged(text), "an already fogged source is not fogged twice");
        expect(text.size() > std::string_view(meshgloss_shader_opaque).size(), "the source only grows");
    }
    expect(source::fogged(meshgloss_shader_alpha).has_value(), "the blended (alpha) MeshGloss adapter can be fogged");
    const auto additive = source::fogged(eawr::presentation::godot_backend::legacy::mesh_additive_reflection::shader(
        eawr::presentation::RenderPass::transparent));
    expect(additive && additive->rfind("ALBEDO = mix(eawr_distance_fog_color, ALBEDO, eawr_distance_fog_factor);")
                   != std::string::npos,
           "the additive reflection is blended toward the fog colour before it is added (R-FOG-08)");
    expect(!source::fogged(R"(shader_type spatial;
render_mode blend_mul;
void fragment() { ALBEDO = vec3(1.0); }
)"),
           "a multiplied source is left alone");
    expect(!source::fogged(R"(shader_type spatial;
void vertex() { }
)"), "a source without a fragment stage is left alone");
    constexpr std::string_view ground = R"(shader_type spatial;
void vertex() { }
void fragment() { ALBEDO = vec3(0.5); }
void light() { DIFFUSE_LIGHT += vec3(1.0); }
)";
    const auto faded = source::fogged(ground);
    const auto covered = faded ? source::with_fogged_multiply(*faded, "sight()", FogCurve{2.0F, 1.0F}) : std::nullopt;
    const auto own = covered ? covered->find("ALBEDO = mix(eawr_distance_fog_color, ALBEDO, ") : std::string::npos;
    const auto pass = covered ? covered->find("ALBEDO *= mix(eawr_distance_fog_color, sight(), min(exp(-2.000000") : std::string::npos;
    expect(own != std::string::npos && pass != std::string::npos && own < pass && pass < covered->find("void light()"),
           "the ground fades first, then the fog-of-war pass multiplies it, faded by its own curve (R-FOG-09)");
    // Ground without a fog-of-war grid is ground in full sight: the text of the grid with white for the sight, each step with its own curve.
    const auto thick = source::fogged(ground, FogCurve{3.0F, 0.5F});
    auto grid = thick ? source::with_fogged_multiply(*thick, "sight()", FogCurve{2.0F, 1.0F}) : std::nullopt;
    const auto seen = thick ? source::with_fogged_multiply(*thick, "vec3(1.0)", FogCurve{2.0F, 1.0F}) : std::nullopt;
    if (const auto at = grid ? grid->find("sight()") : std::string::npos; at != std::string::npos) grid->replace(at, 7U, "vec3(1.0)");
    const auto white = seen ? seen->find("ALBEDO *= mix(eawr_distance_fog_color, vec3(1.0), min(exp(-2.000000") : std::string::npos;
    expect(white != std::string::npos && seen->find("exp(-3.000000") < white && grid == seen,
           "ground in full sight is multiplied by white, which fades to the fog colour by the second curve (R-FOG-09)");
    expect(!source::with_fogged_multiply(ground, "sight()"), "a second pass needs a fogged ground");
    const auto no_vertex = source::fogged(R"(shader_type spatial;
void fragment() { ALBEDO = vec3(0.5); }
)");
    expect(no_vertex && no_vertex->find("void vertex()") != std::string::npos
               && no_vertex->find("void vertex()") < no_vertex->find("void fragment()"),
           "a source without a vertex stage gets one that only computes the factor");
}

} // namespace

void fog_globals_never_carry_over() {
    DistanceFog fogged;
    fogged.enabled = true;
    fogged.color = {0.2F, 0.4F, 0.8F};
    fogged.start_distance = 500.0F;
    fogged.end_distance = 5000.0F;
    const FogGlobals on = fog_globals(fogged);
    expect(!(on == FogGlobals{}) && on.color == fogged.color, "a fogged scene sets its constants and colour");
    expect(on.enabled == 1.0F && FogGlobals{}.enabled == 0.0F && fog_globals(std::nullopt).enabled == 0.0F,
           "the fog-enabled value is 1 only while the scene's fog is on (R-FOG-01)");
    // The next scene: no record, a disabled record and an unusable range all go back to neutral.
    expect(fog_globals(std::nullopt) == FogGlobals{}, "a scene without fog sets neutral values (0, 1) and white");
    DistanceFog disabled = fogged;
    disabled.enabled = false;
    expect(fog_globals(disabled) == FogGlobals{}, "a disabled fog sets neutral values");
    DistanceFog empty_range = fogged;
    empty_range.end_distance = empty_range.start_distance;
    expect(fog_globals(empty_range) == FogGlobals{}, "an unusable range sets neutral values");
    expect(fog_factor(fog_globals(std::nullopt).vals, 123456.0F) == 1.0F, "neutral values give factor 1 at any distance");
}

void scenes_keep_their_own_fog() {
    const int menu = 0, battle = 0, helper = 0;
    const FogGlobals fog = fog_globals(DistanceFog{true, {0.2F, 0.4F, 0.8F}, 500.0F, 3500.0F});
    SceneFogs fogs;
    expect(fogs.drawn() == FogGlobals{}, "without a scene nothing is fogged");
    fogs.set(&menu, FogGlobals{});
    fogs.set(&battle, fog);
    expect(fogs.drawn() == fog, "the scene that set its fog last is drawn");
    fogs.leave(&helper);
    expect(fogs.drawn() == fog, "a renderer without a scene does not change the fog when it goes (#8286)");
    fogs.show(&battle, false);
    expect(fogs.drawn() == FogGlobals{}, "the overview draws no fog (R-FOG-08)");
    fogs.set(&battle, fog);
    expect(fogs.drawn() == FogGlobals{}, "an environment change in the overview keeps the fog off");
    fogs.show(&battle, true);
    expect(fogs.drawn() == fog, "leaving the overview draws it again");
    fogs.set(&menu, FogGlobals{});
    expect(fogs.drawn() == FogGlobals{}, "a scene without fog that becomes current draws none");
    fogs.set(&battle, fog);
    fogs.show(&battle, false);
    fogs.leave(&battle);
    expect(fogs.drawn() == FogGlobals{}, "a scene that ends leaves no fog behind");
    fogs.set(&battle, fog);
    expect(fogs.drawn() == fog, "the next scene does not inherit the overview switch");
}

int main() {
    scenes_keep_their_own_fog();
    value_contracts();
    effect_contracts();
    decode_contracts();
    program_contracts();
    source_contracts();
    fog_globals_never_carry_over();
    if (failures != 0) { std::cerr << failures << " distance fog check(s) failed\n"; return 1; }
    std::cout << "distance fog contracts passed\n";
    return 0;
}
