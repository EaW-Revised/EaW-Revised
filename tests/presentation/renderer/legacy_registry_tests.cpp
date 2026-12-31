#include "legacy_family_support.hpp"
#include "../../../apps/viewer/src/ability_shells.hpp"
#include "legacy/battle_filters.hpp"
#include "depth_band_source.hpp"
#include "fade_order.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace legacy_family_test_support {

// The renderer's original selector table (renderer_contract.cpp), as
// program and technique.
constexpr std::array<std::pair<std::string_view, std::string_view>, 8> original_selectors{{
    {"MeshGloss.fx", "sph_t0"}, {"MeshAlpha.fx", "sph_t1"}, {"MeshAlphaGloss.fx", "sph_t1"},
    {"BatchMeshAlpha.fx", "sph_t1"}, {"BatchMeshGloss.fx", "sph_t1"}, {"MeshBumpColorize.fx", "t0"},
    {"RSkinBumpColorize.fx", "sph_t0"}, {"RSkinGloss.fx", "sph_t1"}}};

// The quoted techniques a program has, original row first, as a rejection
// names them.
[[nodiscard]] std::string supported_techniques(const std::string_view program) {
    std::string result;
    for (const auto& [original, technique] : original_selectors) {
        if (original == program) result += "'" + std::string(technique) + "'";
    }
    for (const legacy::Family& family : legacy::registry()) {
        if (family.program == program) result += (result.empty() ? "'" : ", '") + std::string(family.technique) + "'";
    }
    return result;
}

// CEM-32: an invented light state (render axes; per channel the three direction terms, the constant and two of the three
// squared terms, whose sum is zero) and the sixteen lobes the effect's own per-draw step gives for it. The rows are results
// recorded from the mod's effect; test_mesh_bump_lobes_shader.py reads the same table.
using ChannelTerms = std::array<float, 6>;
constexpr std::array<ChannelTerms, 3> lobe_light_all{{
    {0.10F, 0.32F, -0.21F, 0.55F, 0.06F, -0.09F}, {0.08F, 0.30F, -0.17F, 0.50F, 0.05F, -0.08F}, {0.05F, 0.27F, -0.12F, 0.48F, 0.03F, -0.05F}}};
constexpr std::array<ChannelTerms, 3> lobe_light_fill{{
    {-0.06F, 0.12F, 0.07F, 0.30F, 0.02F, -0.03F}, {-0.05F, 0.13F, 0.08F, 0.31F, 0.02F, -0.02F}, {-0.03F, 0.15F, 0.10F, 0.35F, 0.01F, -0.04F}}};
struct LobeRow final { std::array<float, 4> direction, color; };
constexpr std::array<LobeRow, 16> recorded_lobes{{
    {{-0.316867F, 0.808504F, 0.495901F, 0.319895F}, {0.586348F, 0.620176F, 0.692978F, 0.000000F}},
    {{0.396544F, 0.516013F, -0.759265F, 0.170827F}, {1.281214F, 1.135060F, 0.983459F, 0.000000F}},
    {{0.228918F, 0.842443F, -0.487736F, 0.703456F}, {1.286203F, 1.160903F, 1.045712F, 0.000000F}},
    {{0.669503F, -0.421231F, 0.611825F, 0.717167F}, {0.179501F, 0.165808F, 0.184710F, 0.000000F}},
    {{-0.898426F, -0.421231F, -0.124078F, 0.717167F}, {0.185763F, 0.172325F, 0.208123F, 0.000000F}},
    {{0.898426F, 0.421231F, 0.124078F, 0.717167F}, {0.980083F, 0.880926F, 0.783180F, 0.000000F}},
    {{-0.669503F, 0.421231F, -0.611825F, 0.717167F}, {0.964808F, 0.873085F, 0.799414F, 0.000000F}},
    {{0.424877F, 0.000000F, -0.905251F, 0.717167F}, {1.050596F, 0.909376F, 0.761553F, 0.000000F}},
    {{0.316867F, -0.808504F, -0.495901F, 0.319895F}, {0.000000F, 0.000000F, 0.000000F, 0.000000F}},
    {{-0.228918F, -0.842443F, 0.487736F, 0.717167F}, {0.000000F, 0.000000F, 0.000000F, 0.000000F}},
    {{0.000000F, 1.000000F, 0.000000F, 2.066796F}, {1.100000F, 1.020000F, 0.970000F, 1.000000F}},
    {{0.000000F, -1.000000F, 0.000000F, 0.000000F}, {0.000000F, 0.000000F, 0.000000F, 1.000000F}},
    {{1.000000F, 0.000000F, 0.000000F, 0.000000F}, {0.810000F, 0.710000F, 0.610000F, 1.000000F}},
    {{-1.000000F, 0.000000F, 0.000000F, 0.000000F}, {0.410000F, 0.390000F, 0.410000F, 1.000000F}},
    {{0.000000F, 0.000000F, -1.000000F, 0.000000F}, {1.100000F, 1.020000F, 0.970000F, 1.000000F}},
    {{0.000000F, 0.000000F, 1.000000F, 0.000000F}, {0.000000F, 0.000000F, 0.000000F, 1.000000F}},
}};

// The terms the shader reads for the fill above plus one sun toward (0.8, 0.36, -0.48) of colour (1.2, 1.1, 0.9);
// test_mesh_bump_lobes_shader.py reads this table too.
constexpr std::array<std::array<float, 4>, 25> recorded_light_terms{{
    {0.310000F, 0.310000F, 0.380000F, 0.248610F},
    {-0.120000F, -0.100000F, -0.060000F, 0.021334F},
    {0.240000F, 0.260000F, 0.300000F, -0.004199F},
    {0.140000F, 0.160000F, 0.200000F, -0.021222F},
    {0.000000F, 0.000000F, 0.000000F, 0.000000F},
    {0.000000F, 0.000000F, 0.000000F, 0.000000F},
    {0.000000F, 0.000000F, 0.000000F, 0.000000F},
    {0.010000F, 0.020000F, -0.020000F, 0.000000F},
    {-0.040000F, -0.020000F, -0.070000F, 0.000000F},
    {0.120000F, 0.110000F, 0.090000F, 0.553410F},
    {0.600000F, 0.550000F, 0.450000F, 0.000000F},
    {0.540000F, 0.495000F, 0.405000F, 0.000000F},
    {-0.034727F, -0.394006F, 0.918451F, 0.000000F},
    {0.552782F, 0.394006F, 0.734296F, 0.000000F},
    {0.954221F, 0.000000F, -0.299101F, 0.000000F},
    {0.587496F, 0.787995F, -0.184151F, 0.000000F},
    {0.172545F, 0.182227F, 0.234106F, 0.183915F},
    {0.553828F, 0.516657F, 0.474828F, 0.521540F},
    {0.421728F, 0.430902F, 0.471151F, 0.431857F},
    {0.107970F, 0.091530F, 0.080551F, 0.094232F},
    {0.738553F, 0.697790F, 0.625193F, 0.701215F},
    {0.915984F, 0.922152F, 0.914488F, 0.920287F},
    {0.003984F, 0.006152F, 0.000000F, 0.005247F},
    {1.145600F, 1.096800F, 1.009200F, 1.100850F},
    {0.425600F, 0.416800F, 0.409200F, 0.418122F},
}};

void light_term_contracts() {
    namespace hull = legacy::mesh_bump_lobes_colorize;
    namespace term = hull::term;
    constexpr std::array<float, 3> sun{0.8F, 0.36F, -0.48F}, sun_color{1.2F, 1.1F, 0.9F};
    hull::LightMatrices fill{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const auto& [x, y, z, constant, xx, yy] = lobe_light_fill[channel];
        fill[channel] = {xx, 0.0F, 0.0F, x, 0.0F, yy, 0.0F, y, 0.0F, 0.0F, -xx - yy, z, x, y, z, constant};
    }
    hull::LightMatrices all = fill;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        for (std::size_t column = 0; column < 3; ++column) {
            for (std::size_t row = 0; row < 3; ++row) {
                all[channel][column * 4 + row] += sun_color[channel] * (0.45F * sun[column] * sun[row] - (row == column ? 0.15F : 0.0F));
            }
            all[channel][column * 4 + 3] += sun_color[channel] * 0.25F * sun[column];
            all[channel][12 + column] += sun_color[channel] * 0.25F * sun[column];
        }
        all[channel][15] += sun_color[channel] * 0.25F;
    }
    const auto terms = hull::light_terms(all, fill, sun, sun_color);
    for (std::size_t row = 0; row < term::count; ++row) {
        for (std::size_t part = 0; part < 4; ++part) {
            check(near(terms[row][part], recorded_light_terms[row][part], 2.0e-5F),
                "light term " + std::to_string(row) + " part " + std::to_string(part) + " is the recorded one");
        }
    }
    // The few terms give the matrices' own light in every direction, and the sun's share follows from its angle alone.
    constexpr std::array<std::array<float, 3>, 4> ways{{{0.6F, 0.0F, 0.8F}, {-0.48F, 0.64F, 0.6F}, {0.0F, -1.0F, 0.0F}, {0.8F, 0.36F, -0.48F}}};
    const auto gives_the_light = [&](const auto& found, const hull::LightMatrices& whole, const hull::LightMatrices& rest) {
        for (const std::array<float, 3>& n : ways) {
            const float t = n[0] * sun[0] + n[1] * sun[1] + n[2] * sun[2];
            for (std::size_t channel = 0; channel < 3; ++channel) {
                const auto part = [&](const std::size_t at) { return found[at][channel]; };
                const float even = part(0) + n[0] * n[1] * part(4) + n[1] * n[2] * part(5) + n[2] * n[0] * part(6)
                    + n[0] * n[0] * part(7) + n[1] * n[1] * part(8);
                const float odd = n[0] * part(1) + n[1] * part(2) + n[2] * part(3);
                const float with_sun = even + odd + part(9) + t * (part(10) + t * part(11));
                check(near(std::max(even + odd, 0.0F), hull::detail::light_toward(rest, n)[channel], 2.0e-5F)
                          && near(std::max(even - odd, 0.0F), hull::detail::light_toward(rest, {-n[0], -n[1], -n[2]})[channel], 2.0e-5F)
                          && near(std::max(with_sun, 0.0F), hull::detail::light_toward(whole, n)[channel], 2.0e-5F),
                    "the light terms give the light of the matrices");
            }
        }
    };
    gives_the_light(terms, all, fill);
    // The same with every squared term in the fill and no sun.
    gives_the_light(hull::light_terms(all, all, sun, sun_color), all, all);
    // A lobe left out without a loss: beside the sun it has no strength.
    check(hull::light_lobes(all, fill, sun).direction[1][3] == 0.0F, "the lobe toward the sun's share has no strength");
}

void light_lobe_contracts() {
    namespace hull = legacy::mesh_bump_lobes_colorize;
    const auto matrices = [](const std::array<ChannelTerms, 3>& terms) {
        hull::LightMatrices result{};
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const auto& [x, y, z, constant, xx, yy] = terms[channel];
            result[channel] = {xx, 0.0F, 0.0F, x, 0.0F, yy, 0.0F, y, 0.0F, 0.0F, -xx - yy, z, x, y, z, constant};
        }
        return result;
    };
    const auto all = matrices(lobe_light_all), fill = matrices(lobe_light_fill);
    const auto lobes = hull::light_lobes(all, fill, {0.8F, 0.36F, -0.48F});
    for (std::size_t lobe = 0; lobe < hull::lobe_count; ++lobe) {
        for (std::size_t part = 0; part < 4; ++part) {
            check(near(lobes.direction[lobe][part], recorded_lobes[lobe].direction[part], 2.0e-5F)
                      && near(lobes.color[lobe][part], recorded_lobes[lobe].color[part], 2.0e-5F),
                "light lobe " + std::to_string(lobe) + " part " + std::to_string(part) + " is the recorded one");
        }
    }
    // Light without a direction, and light from straight above: every direction stays a unit vector.
    hull::LightMatrices even{}, above{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        even[channel][15] = 0.3F;
        above[channel][15] = 0.3F;
        above[channel][13] = above[channel][7] = 0.4F;
    }
    for (const auto& state : {hull::light_lobes(even, even, {0.0F, 1.0F, 0.0F}), hull::light_lobes(above, above, {0.0F, 1.0F, 0.0F}),
             hull::light_lobes({}, {}, {0.0F, 1.0F, 0.0F})}) {
        for (const auto& direction : state.direction) {
            check(near(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2], 1.0F, 1.0e-5F),
                "a light lobe's direction has unit length in every light");
        }
    }
    const auto plain = hull::light_lobes(even, even, {0.0F, 1.0F, 0.0F});
    check(plain.direction[hull::main_lobe] == std::array<float, 4>{0.0F, 0.0F, -1.0F, 0.0F},
        "light without a direction leaves the main lobe on the original's +Y axis with no strength");

    auto material = selector(hull::family, RenderPass::opaque);
    const auto source = legacy::shader_source(material);
    check(rejection(material).empty() && source && legacy::reads_light_lobes(material) && legacy::reads_sky_cube(material)
              && legacy::authored_binormals(material) && legacy::receives_shadows(material) && !legacy::reads_effect_time(material)
              && hull::shader(RenderPass::transparent).empty(),
        "the lobe hull is an opaque, shadowed hull with authored binormals, the sky cube and the light lobes");
    check(source && source->find("uniform vec4 eawr_light_terms[" + std::to_string(hull::term::count) + "];") != std::string_view::npos
              && source->find("render_mode unshaded,") != std::string_view::npos
              && source->find("ALBEDO = eawr_stored_albedo(") != std::string_view::npos
              && source->find("instance uniform vec2 eawr_tread_offset") != std::string_view::npos
              && source->find("instance uniform vec4 eawr_unit_colorization") != std::string_view::npos
              && source->find("instance uniform vec3 eawr_unit_light_scale") != std::string_view::npos,
        "the lobe hull reads the light terms and keeps the hooks for shadows, stored colour, team colour, light scale and treads");
    check(!legacy::reads_light_lobes(selector(legacy::bump_colorize::mesh_family, RenderPass::opaque)),
        "the stock hull reads no light lobes");
}

void registry_contracts() {
    light_lobe_contracts();
    light_term_contracts();
    {
        // A translated program has no registered family; its own flag asks the upload for the CUSTOM0 binormal.
        MaterialDescription translated;
        translated.route = presentation::MaterialRoute::modern_spatial;
        translated.program = "shader_type spatial;";
        check(!legacy::authored_binormals(translated) && !legacy::carries_custom0(translated),
            "a translated program that reads no binormal carries no CUSTOM0 channel");
        translated.authored_binormals = true;
        check(legacy::authored_binormals(translated) && legacy::carries_custom0(translated)
            && legacy::authored_normal(translated) == legacy::AuthoredNormal::unread, "a translated program that reads the binormal carries CUSTOM0");
    }
    constexpr std::size_t expected_families = 45;
    const auto registry = legacy::registry();
    check(registry.size() == expected_families,
        "the registry includes skinned families and the missing-effect placeholder");
    const std::vector<std::tuple<std::string_view, std::string_view, std::string_view, bool, bool, bool>> expected{
        {"MeshAdditive.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditiveOffset.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditiveVColor.fx", "t0", "t0_p0", false, true, false},
        {"MeshSolidColor.fx", "t0", "t0_p0", true, false, false},
        {"MeshGlossColorize.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"Tree.fx", "sph_t1", "sph_t1_p0", true, false, false},
        {"Grass.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"MeshBumpColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinBumpColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"BatchMeshGloss.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"BatchMeshAlpha.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"MeshAlphaGloss.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"eawr_missing_effect", "fallback", "opaque", true, false, true},
        {"MeshAdditive2x.fx", "t0", "t0_p0", false, true, false},
        {"MeshBumpSpecGlowColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshBumpSpecColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinAdditive.fx", "t0", "t0_p0", false, true, false},
        {"RSkinAlpha.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"MeshShield.fxo", "t0", "t0_p0", false, true, false},
        {"MeshShieldFarseer.fxo", "sph_t3", "sph_t3_p0", false, true, false},
        {"Planet_Deathstar.fx", "sph_t3", "sph_t3_p0", true, false, true},
        {"Planet_Shim_Closeup.fx", "sph_t3", "sph_t3_p0", true, false, true},
        {"MeshAdditive_CityLights_Closeup.fx", "t0", "t0_p0", false, true, false},
        {"MeshAlphaScroll.fx", "sph_t1", "sph_t1_p0", false, true, false},
        {"RSkinAlphaGloss.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"RSkinGlossColorize.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"MeshGlow.fx", "sph_t0", "sph_t0_p0", true, false, false},
        {"MeshBumpLight.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshBumpReflectColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinBumpReflectColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshBumpReflectColorize1.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshHeat.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditive.fx", "t0_anisotropic", "t0_p0", false, true, false},
        {"TerrainMeshBump.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"TerrainMeshGloss.fx", "sph_t1", "sph_t1_p0", true, false, true},
        {"MeshBumpAlphaColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"FSAMeshGlow.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"MeshAdditiveReflection.fx", "sph_t2", "sph_t2_p0", false, true, false},
        {"alDefault.fx", "vertex_lit", "vertex_lit_p0", true, false, true},
        {"stargate3.fx", "Complete", "ambient", true, false, false},
        {"Nebula.fx", "t0", "t0_p0", false, true, false},
        {"MeshBumpLobesColorize.fx", "sph_t2", "p0", true, false, true},
        {"MeshAlphaScrollLit.fx", "sph_t0", "sph_t0_p0", false, true, false},
        {"MeshGlowBrightness.fx", "sph_t0", "sph_t0_p0", true, false, false},
        {"MeshAlphaLit.fx", "sph_t0", "sph_t0_p0", false, true, false},
    };
    check(expected.size() == expected_families, "every registry row is written down here");
    for (std::size_t index = 0; index < expected.size() && index < registry.size(); ++index) {
        const auto& [program, technique, pass_name, opaque, transparent, shadows] = expected[index];
        const legacy::Family& family = registry[index];
        check(family.program == program && family.technique == technique && family.pass_name == pass_name
                && family.opaque == opaque && family.transparent == transparent
                && family.receives_shadows == shadows,
            std::string("registry row ") + std::string(program) + " has its exact selector, passes and shadow policy");
        check(legacy::find_family(program, technique) == &family, "find_family returns the registry row");
        check(family.reads_wind == (program == "Tree.fx" || program == "Grass.fx"),
            std::string("registry row ") + std::string(program) + " reads the scene wind only for Tree and Grass");
        check(family.clump_centres == (program == "Grass.fx"),
            std::string("registry row ") + std::string(program) + " asks for the middle of a clump only for Grass");
        check(family.fog_of_war_at_place == (program == "Tree.fx"),
            std::string("registry row ") + std::string(program) + " darkens as a whole only for Tree (FOW-06)");
    }
    // BP-75: a planet, a nebula or a sky can use any of our shaders, so each takes the factor, at the end of its vertex stage.
    namespace depth_band = eawr::presentation::godot_backend::depth_band_source;
    const std::string scaled = "    POSITION.z *= 1.0e-12;\n}";
    for (const legacy::Family& family : registry) {
        for (const auto pass : {RenderPass::opaque, RenderPass::transparent}) {
            const std::string_view source = family.shader(pass);
            if (source.empty()) continue;
            const auto banded = depth_band::banded(source, 1.0e-12F);
            check(banded && banded->find(scaled) != std::string::npos && banded->find("DEPTH = ") == source.find("DEPTH = "),
                std::string(family.program) + " takes the depth band in its vertex stage and leaves DEPTH alone");
        }
    }
    check(depth_band::banded("shader_type spatial;\nvoid fragment() {}\n", 1.0e-24F).value_or("").find("void vertex() {\n    POSITION = ")
            != std::string::npos, "a source without a vertex stage gets one");
    check(!depth_band::banded("render_mode skip_vertex_transform;", 0.5F) && !depth_band::banded("void vertex() { return; }", 0.5F)
            && !depth_band::banded("void vertex() { POSITION = vec4(0.0); }", 0.5F) && !depth_band::banded("", 1.0F)
            && !depth_band::banded("", 0.0F), "a source that places its vertices itself is refused");
    for (std::size_t left = 0; left < registry.size(); ++left) {
        for (const auto& [program, technique] : original_selectors) {
            check(registry[left].program != program || registry[left].technique != technique,
                "a legacy/ family must not shadow an original selector row");
        }
        for (std::size_t right = left + 1; right < registry.size(); ++right) {
            check(registry[left].program != registry[right].program
                    || registry[left].technique != registry[right].technique,
                "registry selectors are unique");
        }
    }
    for (const std::string_view absent : {"meshadditive.fx", "MeshAdditive", "MeshAdditive.fxo",
             "default.fx", "Planet.fx", "Nebula.fxo", "TerrainRenderBump.fx"}) {
        for (const std::string_view technique : {"t0", "sph_t0", "sph_t1", "sph_t2"}) {
            check(legacy::find_family(absent, technique) == nullptr,
                std::string("no family is found for ") + std::string(absent));
        }
    }
    check(legacy::find_family("MeshBumpColorize.fx", "t0") == nullptr
            && legacy::find_family("RSkinBumpColorize.fx", "sph_t0") == nullptr
            && legacy::find_family("MeshBumpColorize.fx", "SPH_T2") == nullptr,
        "the fixed-function bump rows stay original selectors; techniques match exactly");
    check(legacy::receives_shadows(selector(registry[0], RenderPass::transparent)) == false,
        "an unlit legacy/ family is compiled unshaded under shadows");
    MaterialDescription original = selector(registry[0], RenderPass::opaque);
    original.program = "MeshGloss.fx";
    check(legacy::receives_shadows(original), "original selectors keep the shadow-receiving rule");
    for (const std::string_view program : {"MeshAlpha.fx", "MeshAlphaGloss.fx", "BatchMeshAlpha.fx"}) {
        MaterialDescription late = selector(registry[0], RenderPass::transparent);
        late.program = std::string(program);
        late.technique = "sph_t1";
        late.pass_name = "sph_t1_p0";
        check(!legacy::receives_shadows(late), "the fixed-function see-through effects are drawn after the shadows too (FOW-04)");
    }
    check(legacy::uniforms(original).empty(), "original selectors get no legacy/ uniforms");
    auto missing = selector(legacy::missing_effect::family, RenderPass::opaque);
    missing.bindings.push_back({"Color", eawr::assets::Vec4f{1.0F, 0.0F, 1.0F, 0.0F}});
    missing.bindings.push_back({"BaseTexture", std::string("invented-not-loaded.dds")});
    const auto fallback_uniforms = legacy::uniforms(missing);
    check(fallback_uniforms.size() == 1
              && std::get<std::array<float, 3>>(fallback_uniforms[0].value) == std::array<float, 3>{0.0F, 1.0F, 0.0F},
          "ALDEFAULT-01 uses green independently of authored colour, alpha and texture names");
}

// FW-31: the shield effect reads no strength, so its surface keeps it. The placeholder of a missing effect is another
// program and fades with its object, also where it stands for a shield or a cloak.
void shield_strength_contracts() {
    // WST-12: a cloak switches every sub-object that has the word in its name.
    for (const char* hull : {"BaseMesh", "BaseMesh_LOD0", "basemesh_00", "BASEMESH01"})
        check(godot_backend::cloak_switches(hull, godot_backend::cloak_base_mesh_name), "a cloak hides every mesh of the hull");
    for (const char* other : {"lighting", "Mesh", "HP_Lft_TB", ""})
        check(!godot_backend::cloak_switches(other, godot_backend::cloak_base_mesh_name), "a cloak leaves the other meshes");
    const auto cloak = [](std::initializer_list<const char*> names, const int lod) {
        eawr::assets::Model model;
        for (const char* name : names) model.meshes.emplace_back().name = name;
        return godot_backend::stealth_mesh_indices(model, lod);
    };
    using Meshes = std::vector<std::uint32_t>;
    check(cloak({"BaseMesh_LOD1", "BaseMesh_LOD0", "stealth"}, 1) == Meshes{2}, "a cloak without a level of detail is drawn at every level");
    check(cloak({"BaseMesh", "Stealth_LOD2", "Stealth_LOD1", "Stealth_LOD0"}, 1) == Meshes{2}, "a cloak has the level of detail of its model");
    check(cloak({"Stealth_Left_LOD1", "Stealth_LOD2", "Stealth", "Stealth_Right_LOD1"}, 1) == Meshes{0, 2, 3},
          "every part of a cloak is drawn, with a level or without");
    check(cloak({"BaseMesh_LOD1", "Stealth_LOD0", "Stealth"}, 1) == Meshes{2}, "a cloak mesh of another level is not drawn, as with every mesh");
    check(cloak({"BaseMesh", "shield"}, 0).empty(), "a model without a cloak has none");
    // BP-22, WST-12, WLAB-58: the abilities that switch sub-objects, the same for every unit that is drawn.
    struct Ability { std::string type; };
    struct Type { std::vector<Ability> abilities; };
    struct Ship { bool placement_preview{}, defend_shell{true}, stealth_shell{true}; };
    const auto shells = [](const Type* type, const bool preview = false) {
        Ship ship{preview};
        godot_backend::mark_ability_shells(ship, type);
        return std::pair{ship.defend_shell, ship.stealth_shell};
    };
    const Type stealth{.abilities = {Ability{"HUNT"}, Ability{"STEALTH"}}}, force{.abilities = {Ability{"FORCE_CLOAK"}}};
    const Type defend{.abilities = {Ability{"DEFEND"}}}, other{.abilities = {Ability{"STUN"}}};
    check(shells(&stealth) == std::pair{false, true} && shells(&force) == std::pair{false, true}, "both cloaks switch the cloak of a model");
    check(shells(&defend) == std::pair{true, false} && shells(&other) == std::pair{false, false}, "a type without a cloak has none");
    check(shells(nullptr) == std::pair{false, false} && shells(&stealth, true) == std::pair{false, false}, "nor has a type without a row, or a placement clone");
    check(godot_backend::cloak_shell_surface("Stealth_LOD1", "MeshShield.fx") && !godot_backend::cloak_shell_surface("Stealth_LOD1", "RSkinAdditive.fx")
              && !godot_backend::cloak_shell_surface("shield", "MeshShield.fx"),
          "only a cloak with a shield effect is drawn as a shell");
    eawr::assets::Submesh surface;
    {
        // LBS-12: a dome takes its object's colour in place of the material's own, whatever the case of the name.
        const auto colour_of = [](const MaterialDescription& material) {
            return godot_backend::legacy::bindings::vector_or(material, "Color", {});
        };
        MaterialDescription dome{};
        dome.bindings = {{"EdgeBrightness", 0.5F}, {"Color", eawr::assets::Vec4f{1.0F, 1.0F, 1.0F, 1.0F}}};
        godot_backend::tint_shield(dome, {0.25F, 0.5F, 0.75F, 1.0F});
        check(dome.bindings.size() == 2 && colour_of(dome) == std::array{0.25F, 0.5F, 0.75F, 1.0F}, "a dome has its object's colour");
        dome.bindings.pop_back();
        godot_backend::tint_shield(dome, {0.5F, 0.5F, 0.5F, 1.0F});
        check(dome.bindings.size() == 2 && colour_of(dome) == std::array{0.5F, 0.5F, 0.5F, 1.0F}, "also without a colour in the material");
    }
    surface.shader = "MeshShield.fx";
    surface.parameters.push_back({"Color", eawr::assets::ParameterKind::vector4, eawr::assets::Vec4f{1.0F, 1.0F, 1.0F, 1.0F}});
    for (const bool cloak : {false, true}) {
        const auto shell = godot_backend::meshshield_material(surface, cloak);
        check(legacy::keeps_strength(shell) && shell.pass == RenderPass::transparent, "a shield surface keeps its strength");
        // BP-23: the bright side belongs to the mesh, however its bone stands in the ship.
        check(legacy::authored_normal(shell) == legacy::AuthoredNormal::channel && legacy::carries_custom0(shell)
                && shell.program.find("CUSTOM0.y + EdgeBrightness") != std::string::npos
                && shell.program.find("NORMAL.y") == std::string::npos,
            "a shield surface takes its bright side from the normal of its own mesh");
        const auto missing = godot_backend::meshshield_material(surface, cloak, true);
        check(!legacy::keeps_strength(missing), "the placeholder of a missing shield effect fades");
        check(missing.program == legacy::missing_effect::family.program && missing.route == presentation::MaterialRoute::legacy_effect
                && missing.pass == RenderPass::opaque && missing.bindings.empty(),
            "and is the placeholder every other surface gets");
    }
}

// EAWR-RENDER-0009: the depth range handed to Godot.
// SAC-33: what the engine draws first, on ships that overlap in the picture.
void fade_order_contracts() {
    using godot_backend::detail::FadingObjects;
    using eawr::sim::EntityId;
    struct Part final { float place{}; float alpha{0.5F}; bool solid{true}; bool drawn{true}; float offset{}; };
    std::map<EntityId, Part> scene;
    FadingObjects objects;
    std::size_t looked{};
    // The engine sorts by the distance minus the offset, the larger one first. `side` is the end of the line the camera stands at.
    const auto drawn = [&](const float side, const float eye = -1000.0F) {
        objects.order<EntityId>(
            [&](const EntityId id) -> std::optional<FadingObjects::Drawn<EntityId>> {
                ++looked;
                const auto found = scene.find(id);
                if (found == scene.end() || !found->second.drawn || found->second.alpha <= 0.0F || found->second.alpha >= 1.0F) return {};
                return {{side * found->second.place - eye, found->second.solid, id}};
            },
            [&](const EntityId id, const std::optional<float> offset) { scene.at(id).offset = offset.value_or(0.0F); });
        std::vector<std::pair<float, EntityId>> order;
        for (const auto& [id, part] : scene) if (part.solid && part.drawn) order.emplace_back(side * part.place - eye - part.offset, id);
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string names;
        for (const auto& [depth, id] : order) names += std::to_string(id) + " ";
        return names;
    };
    // Ship 10 has the parts 10 and 11, ship 20 the parts 20 and 21: a hull and a gun.
    const std::array<EntityId, 2> first{10, 11}, second{20, 21};
    objects.set(first, 0.5F);
    objects.set(second, 0.5F);
    for (const float apart : {300.0F, 0.02F, 0.0F, -0.02F, -300.0F}) for (const float slide : {-250.0F, 0.0F, 0.03F, 250.0F}) {
        scene = {{10, {.place = 0.0F}}, {11, {.place = slide}}, {20, {.place = apart}}, {21, {.place = apart - slide}}};
        const std::string near_first = "10 11 20 21 ", far_first = "20 21 10 11 ";
        check(drawn(1.0F) == (apart > 0.0F ? far_first : near_first) && drawn(-1.0F) == (apart < 0.0F ? far_first : near_first),
            "SAC-33: of two fading ships the farther one is drawn completely first, however close they are and wherever a gun moves");
    }
    scene[12] = {.place = 5.0F, .solid = false};
    const std::array<EntityId, 3> glowing{10, 12, 11};
    objects.set(glowing, 0.5F);
    check(drawn(1.0F) == drawn(1.0F) && scene.at(12).offset == 0.0F, "a see-through part keeps the engine's own sorting");
    // Forty parts far from the middle of a large map: rounding does not swap two that follow each other.
    scene.clear();
    std::vector<EntityId> long_ship;
    std::string expected;
    for (EntityId id = 100; id < 140; ++id) {
        long_ship.push_back(id);
        scene[id] = {.place = 31234.5F + static_cast<float>((id * 7U) % 40U) * 31.3F};
        expected += std::to_string(id) + " ";
    }
    objects.set(long_ship, 0.25F);
    check(drawn(1.0F, -30000.0F) == expected, "SAC-33: forty parts keep their order far from the middle of the map");
    // Away from the middle of the picture, up to the corner of the widest view the camera may have (170 degrees high, 32:9). The
    // engine sorts by the straight distance from the camera to the place of the part, not by the distance along the view.
    {
        using Place = std::array<float, 3>;
        const Place eye{31000.0F, 400.0F, -28000.0F}; // looking along -z
        const float high = std::tan(85.0F * 3.14159265F / 180.0F), wide = high * 32.0F / 9.0F;
        struct Ray final { float x{}, y{}; };
        for (const Ray ray : {Ray{0.0F, 0.0F}, Ray{0.4F, 0.2F}, Ray{-1.0F, 0.0F}, Ray{wide, 0.0F}, Ray{-wide, high}}) {
            const float length = std::sqrt(ray.x * ray.x + ray.y * ray.y + 1.0F);
            for (const float away : {300.0F, 1500.0F, 20000.0F}) {
                const Place middle{eye[0] + ray.x / length * away, eye[1] + ray.y / length * away, eye[2] - away / length};
                // A hull and its guns: to both sides, above, in front, behind, and all of it together.
                const std::array<Place, 7> places{{{0, 0, 0}, {60, 0, 0}, {-60, 0, 0}, {0, 25, 0}, {0, 0, 80}, {0, 0, -80}, {-45, 12, 70}}};
                FadingObjects off_centre;
                std::vector<EntityId> parts;
                std::map<EntityId, float> sorted_by;
                for (std::size_t index = 0; index < places.size(); ++index) parts.push_back(static_cast<EntityId>(300 + index));
                off_centre.set(parts, 0.5F);
                const auto place_of = [&](const EntityId id) {
                    const auto& own = places.at(static_cast<std::size_t>(id - 300));
                    return Place{middle[0] + own[0], middle[1] + own[1], middle[2] + own[2]};
                };
                off_centre.order<EntityId>(
                    [&](const EntityId id) -> std::optional<FadingObjects::Drawn<EntityId>> {
                        return {{godot_backend::detail::fade_part_depth(eye, place_of(id)), true, id}};
                    },
                    [&](const EntityId id, const std::optional<float> offset) {
                        const Place at = place_of(id);
                        sorted_by[id] = static_cast<float>(std::hypot(double(at[0]) - eye[0], double(at[1]) - eye[1], double(at[2]) - eye[2])) - offset.value_or(0.0F);
                    });
                bool in_order = true;
                for (std::size_t index = 1; index < parts.size(); ++index) in_order = in_order && sorted_by.at(parts[index - 1]) > sorted_by.at(parts[index]) + 0.5F;
                check(in_order, "SAC-33: the parts keep their order away from the middle of the picture, up to the corner of the widest view");
            }
        }
    }
    // The work before a picture ends with the last fading object that is drawn, and starts again when one comes back.
    objects.set(long_ship, 1.0F);
    scene = {{10, {.place = 0.0F}}, {11, {.place = 1.0F}}};
    objects.set(first, 0.5F);
    static_cast<void>(drawn(1.0F));
    check(!objects.idle(), "an object that is drawn half strong keeps the work alive");
    for (auto& [id, part] : scene) part.drawn = false; // the fog has taken it out of the picture, and nobody sends a strength any more
    static_cast<void>(drawn(1.0F));
    looked = 0;
    static_cast<void>(drawn(1.0F));
    check(objects.idle() && looked == 0, "an object that is not drawn costs nothing, although it keeps its strength");
    for (auto& [id, part] : scene) part.drawn = true;
    objects.returned(11);
    check(!objects.idle() && drawn(1.0F) == "10 11 " && looked == 2, "it is ordered again when it comes back with the same strength");
    for (auto& [id, part] : scene) part.alpha = 0.0F;
    objects.set(first, 0.0F);
    static_cast<void>(drawn(1.0F));
    check(objects.idle(), "an object at zero costs nothing");
    for (auto& [id, part] : scene) part.alpha = 0.1F;
    objects.set(first, 0.1F);
    check(!objects.idle(), "it is ordered again when its strength comes back");
    for (const auto id : first) objects.forget(id);
    check(objects.idle(), "a retired object is forgotten");
}

void depth_range_contracts() {
    check(eawr::presentation::godot_far_plane(10.0F, 7000.0F) == 7000.0F
              && eawr::presentation::godot_far_plane(1.0F, 15000.0F) == 15000.0F
              && eawr::presentation::godot_far_plane(1.0F, 60000.0F) == 60000.0F,
        "the stock depth ranges pass unchanged");
    check(eawr::presentation::godot_far_plane(1.0F, 4.0e6F) == 4.0e6F && eawr::presentation::godot_far_plane(1.0F, 2.0e6F) == 2.0e6F, "a range within the ratio passes unchanged");
    check(eawr::presentation::godot_far_plane(1.0F, 600000000.0F) == 4.0e6F && eawr::presentation::godot_far_plane(1.0F, 6.0e6F) == 4.0e6F
              && eawr::presentation::godot_far_plane(10.0F, 6.0e9F) == 4.0e7F,
        "Thrawn's Revenge's near 1 / far 6e8 space camera ends at near x 4e6; the ratio holds at any near plane");
    // The float32 fact behind the limit: (far + near) / (far - near) must stay distinguishable from 1.
    const float at_limit = (4.0e6F + 1.0F) / (4.0e6F - 1.0F);
    const float authored = (600000000.0F + 1.0F) / (600000000.0F - 1.0F);
    check(at_limit > 1.0F && authored == 1.0F, "far 6e8 collapses the projection term to 1; the limit keeps it above 1");
    check(eawr::presentation::godot_far_plane(0.0F, 100.0F) == 100.0F && eawr::presentation::godot_far_plane(5.0F, 5.0F) == 5.0F,
        "an unordered or zero-near range is left for the camera validators");
}

void source_contracts() {
    const godot_backend::GodotRenderer::BattleFilters filters{{"Tree.fx", {"BaseTexture"}}, {"Hull.fx", {"NormalTexture"}}};
    const std::string mixed = "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;\n"
        "uniform sampler2D NormalTexture : filter_linear_mipmap, repeat_disable;\n"
        "uniform sampler2D FogTexture : filter_nearest_mipmap, repeat_disable;\n";
    std::string hull = mixed;
    const godot_backend::GodotRenderer::BattleFilters aliases{{"MeshBumpColorize.fx", {"NormalTexture"}}};
    auto aliased = mixed;
    check(legacy::apply_battle_filters(aliased, legacy::battle_filter_program("meshbumpcolorize.FXO", aliases), aliases)
        && aliased.find("NormalTexture : filter_linear_mipmap_anisotropic,") != std::string::npos
        && legacy::battle_filter_program("MeshBumpLobesColorize.fx", aliases).empty(),
        "MT-10: the mounted hull keeps its own request when drawn under a second name, without changing that file");
    check(!legacy::apply_battle_filters(hull, "Other.fx", filters), "MT-10: an unchanged material is not counted");
    check(hull == mixed, "MT-10: another effect with the same texture names keeps its exact source");
    legacy::apply_battle_filters(hull, "Hull.fx", filters);
    check(hull == "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;\n"
        "uniform sampler2D NormalTexture : filter_linear_mipmap_anisotropic, repeat_disable;\n"
        "uniform sampler2D FogTexture : filter_nearest_mipmap, repeat_disable;\n",
        "MT-10: only the named sampler changes and its addressing stays the same");
    const std::regex time_builtin(R"(\bTIME\b)");
    for (const legacy::Family& family : legacy::registry()) {
        const std::string name(family.program);
        for (const RenderPass pass : {RenderPass::opaque, RenderPass::alpha_tested, RenderPass::transparent,
                 RenderPass::post}) {
            const std::string_view source = family.shader(pass);
            check(source.empty() != legacy::admits_pass(family, pass),
                name + " has a source for exactly its admitted render passes");
        }
        const std::string source(family.shader(admitted_pass(family)));
        std::string filtered = source;
        legacy::apply_battle_filters(filtered, name, {});
        check(filtered == source, name + " without a request keeps its source byte for byte");
        if (name == "Tree.fx") {
            legacy::apply_battle_filters(filtered, name, filters);
            check(filtered.find("BaseTexture : filter_linear_mipmap_anisotropic, repeat_enable;") != std::string::npos,
                "MT-10: foliage can replace nearest mip filtering too");
        }
        // The renderer derives shadow variants by replacing this exact prefix.
        check(source.starts_with("\nshader_type spatial;\nrender_mode unshaded, fog_disabled, "),
            name + " source starts with the unshaded, fog-disabled spatial declaration");
        check(source.find("uniform sampler2D BaseTexture") != std::string::npos,
            name + " declares BaseTexture, the renderer's legacy compile probe");
        check(source.find("void fragment()") != std::string::npos, name + " declares fragment()");
        check(!std::regex_search(source, time_builtin), name + " never reads Godot's TIME");
        // Colour policy (docs/rendering.md): stored texels, stored ALBEDO.
        check(source.find("source_color") == std::string::npos
                && source.find("OUTPUT_IS_SRGB") == std::string::npos
                && source.find("eawr_compatibility_") == std::string::npos,
            name + " samples stored texels and writes a stored ALBEDO on every backend");
        const std::size_t writer = source.find(godot_backend::stored_albedo_writer);
        const bool stored_product = source.find("ALBEDO = eawr_stored_albedo(") != std::string::npos;  // MeshShieldFarseer scales the argument
        check(stored_product == (writer != std::string::npos)
                && (writer == std::string::npos
                    || source.find(godot_backend::stored_albedo_writer, writer + 1) == std::string::npos),
            name + " writes a stored product only through its one stored-value ALBEDO writer");
        const std::string fallback = godot_backend::compatibility_source(source);
        check(stored_product
                ? fallback.find(godot_backend::stored_albedo_writer) == std::string::npos
                    && fallback.find(godot_backend::compatibility_albedo_writer) != std::string::npos
                : fallback == source,
            name + " differs on the Compatibility fallback only by the compensated ALBEDO writer");
        // Grass draws its engine-billboarded cards as authored, so both sides; the shield and nebula effects ask for both.
        const std::string_view cull = (family.program == "Grass.fx" || family.program == "MeshShield.fxo" || family.program == "Nebula.fx")
            ? "cull_disabled" : "cull_back";
        check(source.find(cull) != std::string::npos && source.find("depth_test_default") != std::string::npos,
            name + " keeps the renderer-baseline cull (none for Grass, shield and nebula) and depth test");
        const bool lit = source.find("eawr_sph_r") != std::string::npos
            || source.find("eawr_sph_fill_r") != std::string::npos
            || source.find("eawr_light_ambient") != std::string::npos
            || source.find("eawr_light_terms") != std::string::npos;  // the matrices' terms, worked out ahead (CEM-32)
        // The original draws everything see-through after its shadows, trees included (FOW-04).
        check(((lit && !family.transparent && family.program != "Tree.fx") || family.program == legacy::missing_effect::family.program)
                == family.receives_shadows,
            name + " receives shadows for engine lighting or the sourced missing-effect placeholder, see-through effects excepted");
        const auto uniforms = family.uniforms(selector(family, admitted_pass(family)));
        check(!uniforms.empty(), name + " binds typed uniforms");
        for (const legacy::Uniform& item : uniforms) {
            const std::string declaration = "uniform " + std::string(glsl_type(item.value)) + " "
                + std::string(item.name) + " ";
            check(source.find(declaration) != std::string::npos,
                name + " declares " + std::string(item.name) + " with the bound type");
            check(item.name.starts_with("eawr_"), name + " binds only eawr_* uniforms");
        }
    }
    const auto& additive = legacy::mesh_additive::shader_source;
    check(additive.find("render_mode unshaded, fog_disabled, blend_add, depth_draw_never,") != std::string_view::npos
            && additive.find("ALPHA") == std::string_view::npos
            && additive.find("source_color") == std::string_view::npos,
        "MeshAdditive is ONE/ONE (alpha 1), writes no depth and samples stored texels");
    check(additive.find("eawr_scrolled_uv = UV + eawr_effect_time * eawr_uv_scroll_rate;") != std::string_view::npos
            && additive.find("instance uniform vec3 eawr_unit_light_scale = vec3(1.0)") != std::string::npos
            && additive.find("clamp((eawr_unit_hologram.a < 0.0 ? eawr_color : eawr_unit_hologram.rgb) * eawr_light_scale.rgb"
                             " * eawr_unit_light_scale * eawr_light_scale.a, 0.0, 1.0)") != std::string_view::npos,
        "MeshAdditive scrolls the first UV by TIME and saturates the per-vertex colour");
    // #9390: the debug build writes the hologram colour to Color on every MeshAdditive-family surface of a capture point.
    check(additive.find("instance uniform vec4 eawr_unit_hologram = vec4(0.0, 0.0, 0.0, -1.0);") != std::string_view::npos
            && legacy::mesh_additive_2x::shader(RenderPass::transparent).find("eawr_unit_hologram.rgb") != std::string_view::npos,
        "MeshAdditive and MeshAdditive2x take the capture hologram colour per instance, off by default");
    // MT-07: the anisotropic variant is the same adapter with the sampler hint changed.
    std::string expected_anisotropic(additive);
    const std::string_view linear = "filter_linear_mipmap,";
    expected_anisotropic.replace(expected_anisotropic.find(linear), linear.size(), "filter_linear_mipmap_anisotropic,");
    check(legacy::mesh_additive_anisotropic::shader(RenderPass::transparent) == expected_anisotropic
            && legacy::mesh_additive_anisotropic::shader(RenderPass::opaque).empty(),
        "the anisotropic MeshAdditive variant differs from MeshAdditive in its sampler hint alone");
    const std::string_view doubled = legacy::mesh_additive_2x::shader(RenderPass::transparent);
    check(doubled.find("clamp(2.0 * eawr_vertex_color * texture(BaseTexture, eawr_scrolled_uv).rgb, 0.0, 1.0)")
              != std::string_view::npos,
        "doubled additive saturates the sampled product after vertex saturation");
    auto scrolling = selector(legacy::mesh_additive_2x::family, RenderPass::transparent);
    check(!legacy::reads_effect_time(scrolling), "zero-rate doubled additive needs no effect-clock writes");
    scrolling.bindings.push_back({"UVScrollRate", eawr::assets::Vec4f{0.5F, 0.0F, 0.0F, 0.0F}});
    check(legacy::reads_effect_time(scrolling), "scrolling doubled additive reads the existing scene clock");
    const auto& glow_family = legacy::mesh_bump_spec_glow_colorize::family;
    const auto glow = glow_family.shader(RenderPass::opaque);
    check(glow.find("32.0 * specular_texel.a") != std::string_view::npos
              && glow.find("eawr_emissive * normal_texel.a") != std::string_view::npos
              && glow.find(" + eawr_emissive,") == std::string_view::npos,
        "specular map alpha controls exponent, normal alpha controls pixel emission, fill has no emission");
    auto glow_material = selector(glow_family, RenderPass::opaque);
    check(legacy::binding_textures(glow_material).size() == 2,
        "glow samples its own normal and specular texture bindings");
    glow_material.bindings = {{"NormalTexture", std::string("normal.tga")},
        {"SpecularTexture", std::string("specular.tga")}};
    check(rejection(glow_material).empty(), "glow accepts both distinct sampler bindings");
    glow_material.bindings.back().value = 0.5F;
    check(!rejection(glow_material).empty(), "glow rejects a scalar specular texture");
    // Unset samplers (legacy #10242): the ps_2_0 stage reads (0, 0, 0, 1); authored twice still fails closed.
    for (const std::string_view unset : {"NormalTexture", "SpecularTexture", "both"}) {
        auto partial = selector(glow_family, RenderPass::opaque);
        if (unset != "NormalTexture" && unset != "both") partial.bindings.push_back({"NormalTexture", std::string("normal.tga")});
        if (unset != "SpecularTexture" && unset != "both") partial.bindings.push_back({"SpecularTexture", std::string("specular.tga")});
        check(rejection(partial).empty()
                && legacy::unbound_sampler(partial, "NormalTexture") == legacy::UnboundSampler::black_opaque
                && legacy::unbound_sampler(partial, "SpecularTexture") == legacy::UnboundSampler::black_opaque,
            "glow with " + std::string(unset) + " unset is admitted with the ps_2_0 unset texel");
    }
    glow_material.bindings = {{"NormalTexture", std::string("normal.tga")}, {"NormalTexture", std::string("other.tga")}};
    check(!rejection(glow_material).empty(), "glow rejects a duplicated NormalTexture");
    // CEM-26: the bump colorize program with the highlight coloured by GlossTexture and saturated.
    const auto& spec_family = legacy::mesh_bump_spec_colorize::family;
    std::string expected_spec(legacy::bump_colorize::mesh_shader(RenderPass::opaque));
    const std::string_view base_sampler = "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;";
    expected_spec.insert(expected_spec.find(base_sampler) + base_sampler.size(),
        "\nuniform sampler2D GlossTexture : filter_linear_mipmap, repeat_enable;");
    const std::string_view highlight = "eawr_light_specular * eawr_specular * pow(n_dot_h, 16.0) * normal_texel.a";
    expected_spec.replace(expected_spec.find(highlight), highlight.size(),
        "clamp(eawr_light_specular * texture(GlossTexture, UV).rgb * pow(n_dot_h, 16.0) * normal_texel.a, 0.0, 1.0)");
    check(spec_family.shader(RenderPass::opaque) == expected_spec && spec_family.shader(RenderPass::transparent).empty(),
        "MeshBumpSpecColorize differs from MeshBumpColorize in its highlight alone");
    auto spec_material = selector(spec_family, RenderPass::opaque);
    spec_material.bindings = {{"NormalTexture", std::string("normal.dds")}, {"GlossTexture", std::string("spec.dds")}};
    check(rejection(spec_material).empty() && legacy::binding_textures(spec_material).size() == 2
              && legacy::authored_binormals(spec_material) && legacy::receives_shadows(spec_material),
        "MeshBumpSpecColorize samples its normal and specular maps on the authored tangent frame");
    auto skin_additive = selector(legacy::rskin::additive_family, RenderPass::transparent);
    skin_additive.bindings = {{"UVScrollRate", eawr::assets::Vec4f{0.25F, 0.0F, 7.0F, 9.0F}},
        {"eawr_effect_time", 2.5F}};
    check(rejection(skin_additive).empty() && legacy::reads_effect_time(skin_additive)
              && value_of<float>(legacy::uniforms(skin_additive), "eawr_effect_time") == 2.5F,
        "skinned scrolling additive reads the supplied scene clock with the shared bindings");
    auto alpha_scroll = selector(legacy::mesh_alpha_scroll::family, RenderPass::transparent);
    alpha_scroll.bindings = {{"UVScrollRate", eawr::assets::Vec4f{0.5F, -0.25F, 0.0F, 0.0F}}, {"eawr_effect_time", 4.0F}};
    const auto scroll_uniforms = legacy::uniforms(alpha_scroll);
    check(rejection(alpha_scroll).empty() && legacy::reads_effect_time(alpha_scroll)
              && value_of<std::array<float, 2>>(scroll_uniforms, "eawr_uv_scroll_rate")[1] == -0.25F
              && value_of<float>(scroll_uniforms, "eawr_effect_time") == 4.0F,
        "MeshAlphaScroll reads the scene clock and the authored scroll rate");
    const auto scroll_source = legacy::mesh_alpha_scroll::shader(RenderPass::transparent);
    check(scroll_source.find("UV += eawr_effect_time * eawr_uv_scroll_rate;") != std::string_view::npos
            && scroll_source.find("uniform vec2 eawr_uv_scroll_rate") != std::string_view::npos
            && scroll_source.find("ALPHA = base.a * eawr_vertex_diffuse.a;") != std::string_view::npos
            && legacy::mesh_alpha_scroll::shader(RenderPass::opaque).empty(),
        "MeshAlphaScroll scrolls UV in the vertex stage over the shared alpha program, transparent pass only");
    const auto lit_scroll_source = legacy::mesh_alpha_scroll::lit_shader(RenderPass::transparent);
    check(scroll_source.find("2.0 * eawr_vertex_diffuse.rgb * base.rgb, 0.0, 1.0)") != std::string_view::npos
            && lit_scroll_source.find("2.0 * eawr_vertex_diffuse.rgb * base.rgb + eawr_vertex_specular, 0.0, 1.0)") != std::string_view::npos
            && lit_scroll_source.find("UV += eawr_effect_time * eawr_uv_scroll_rate;") != std::string_view::npos
            && legacy::mesh_alpha_scroll::lit_shader(RenderPass::opaque).empty(),
        "the stock form adds no highlight, the other form does (CEM-17)");
    auto lit_scroll = selector(legacy::mesh_alpha_scroll::lit_family, RenderPass::transparent);
    lit_scroll.bindings = alpha_scroll.bindings;
    check(rejection(lit_scroll).empty() && legacy::reads_effect_time(lit_scroll), "the form with a highlight scrolls by the same clock");
    // CEM-33: the same shared program without a scroll, and with the normal of the placed object, not of a merged one.
    auto lit_alpha = selector(legacy::dx8_mesh::mesh_alpha_lit_family, RenderPass::transparent);
    lit_alpha.bindings = {{"Diffuse", eawr::assets::Vec4f{0.25F, 0.5F, 0.75F, 0.375F}}};
    const auto lit_alpha_source = legacy::shader_source(lit_alpha);
    check(rejection(lit_alpha).empty() && !legacy::reads_effect_time(lit_alpha) && lit_alpha_source
            && lit_alpha_source->find("2.0 * eawr_vertex_diffuse.rgb * base.rgb + eawr_vertex_specular, 0.0, 1.0)") != std::string_view::npos
            && lit_alpha_source->find("ALPHA = base.a * eawr_vertex_diffuse.a;") != std::string_view::npos
            && lit_alpha_source->find("CUSTOM0") == std::string_view::npos
            && value_of<std::array<float, 4>>(legacy::uniforms(lit_alpha), "eawr_diffuse")[3] == 0.375F,
        "the MeshAlpha version with a highlight adds it to the shared alpha program");
    alpha_scroll.bindings = {};
    check(!legacy::reads_effect_time(alpha_scroll), "a zero scroll rate needs no per-tick clock write");
    auto skin_alpha_gloss = selector(legacy::rskin::alpha_gloss_family, RenderPass::transparent);
    skin_alpha_gloss.bindings = {{"Diffuse", eawr::assets::Vec4f{0.25F, 0.5F, 0.75F, 0.375F}},
        {"GlossTexture", std::string("gloss.dds")}};
    const auto skin_gloss_source = legacy::shader_source(skin_alpha_gloss);
    check(rejection(skin_alpha_gloss).empty() && skin_gloss_source
              && skin_gloss_source->find("texture(GlossTexture, UV).r") != std::string_view::npos
              && value_of<std::array<float, 4>>(legacy::uniforms(skin_alpha_gloss), "eawr_diffuse")[3] == 0.375F,
        "RSkinAlphaGloss shares the gloss-masked alpha arithmetic and its GlossTexture binding");
    auto mesh_glow_mat = selector(legacy::mesh_glow::family, RenderPass::opaque);
    mesh_glow_mat.bindings = {{"DistortionScale", 0.5F}};
    const auto mesh_glow_source = legacy::shader_source(mesh_glow_mat);
    check(rejection(mesh_glow_mat).empty() && mesh_glow_source
              && mesh_glow_source->find("clamp(eawr_light_scale.rgb * eawr_unit_light_scale * eawr_light_scale.a, 0.0, 1.0)")
                  != std::string_view::npos
              && mesh_glow_source->find("2.0 * texture(BaseTexture, UV).rgb * eawr_vertex_color * eawr_distortion_scale")
                  != std::string_view::npos
              && value_of<float>(legacy::uniforms(mesh_glow_mat), "eawr_distortion_scale") == 0.5F
              && !legacy::receives_shadows(mesh_glow_mat),
        "MeshGlow is the unlit opaque 2 x base x light scale x DistortionScale pass");
    // Each version takes its own parameter and, when a model leaves that out, its own default; the other's plays no part.
    auto bright_glow = selector(legacy::mesh_glow::brightness_family, RenderPass::opaque);
    const auto strength = [](const auto& material) { return value_of<float>(legacy::uniforms(material), "eawr_distortion_scale"); };
    mesh_glow_mat.bindings = {{"BrightnessMulti", 3.0F}};
    bright_glow.bindings = {{"DistortionScale", 0.25F}};
    check(rejection(bright_glow).empty() && legacy::shader_source(bright_glow) == mesh_glow_source
              && strength(mesh_glow_mat) == 1.0F && strength(bright_glow) == 1.0F,
        "MeshGlow without its version's own value: 2 x 1 in one version, 2 in the other");
    bright_glow.bindings = {{"DistortionScale", 0.25F}, {"BrightnessMulti", 3.0F}};
    check(strength(bright_glow) == 1.5F, "the version with BrightnessMulti multiplies by it alone");
    check(legacy::mesh_glow::reference_pixel({0.25F, 0.5F, 1.0F}, {1.0F, 1.0F, 1.0F}, 1.0F)[0] == 0.5F
              && legacy::mesh_glow::reference_pixel({0.75F, 0.5F, 1.0F}, {1.0F, 1.0F, 1.0F}, 1.0F)[0] == 1.0F,
        "MeshGlow saturates at the 8-bit target");
    auto bump_light = selector(legacy::mesh_bump_light::family, RenderPass::opaque);
    bump_light.bindings = {{"NormalTexture", std::string("normal.dds")}, {"Specular", eawr::assets::Vec4f{0.5F, 0.5F, 0.5F, 0.0F}}};
    const auto bump_light_source = legacy::shader_source(bump_light);
    check(rejection(bump_light).empty() && bump_light_source
              && bump_light_source->find("base.rgb * (1.0 + 5.0 * base.a)") != std::string_view::npos
              && bump_light_source->find("normal_texel.a * pow(n_dot_h, 16.0) * eawr_specular * eawr_light_specular") != std::string_view::npos
              && legacy::authored_binormals(bump_light)
              && value_of<std::array<float, 3>>(legacy::uniforms(bump_light), "eawr_specular")[0] == 0.5F,
        "MeshBumpLight lights base x (1 + 5 alpha) with the sun and its highlight per pixel");
    legacy::mesh_bump_light::PixelInputs light_in;
    light_in.base = {0.5F, 0.5F, 0.5F, 0.2F};
    light_in.normal = {0.5F, 0.5F, 1.0F, 1.0F};
    light_in.diffuse = {1.0F, 1.0F, 1.0F};
    light_in.light_diffuse = {1.0F, 1.0F, 1.0F};
    light_in.vertex_diffuse = {0.25F, 0.25F, 0.25F};
    light_in.specular = {0.5F, 0.5F, 0.5F};
    light_in.tangent_half = {0.0F, 0.0F, 1.0F};
    light_in.tangent_light = {0.0F, 0.0F, 1.0F};
    check(legacy::mesh_bump_light::reference_pixel(light_in)[0] == 2.0F * 1.25F * 1.0F + 0.5F,
        "MeshBumpLight reference pixel: 2 (n.L light + vertex) x base (1 + 5a) + normal alpha x n.H^16 x specular");
    light_in.tangent_half = {0.0F, 1.0F, 0.0F};
    check(legacy::mesh_bump_light::reference_pixel(light_in)[0] == 2.0F * 1.25F * 1.0F, "no highlight away from the half vector");
    for (const auto& closeup_source : {legacy::galactic_closeup::body_source, legacy::galactic_closeup::lights_source})
        check(closeup_source.find("eawr_night = clamp(-32.0 * dot(world_normal, eawr_light_direction), 0.0, 1.0);") != std::string_view::npos,
            "night begins sharply at the terminator (CEM-14, CEM-15)");
    check(legacy::galactic_closeup::body_source.find("* eawr_light_diffuse + eawr_fill;") != std::string_view::npos,
        "the light scale dims the fill light and not the sun (CEM-14)");
    // TME-01..TME-04: the land rock and paving effects.
    auto rock = selector(legacy::terrain_mesh::bump_family, RenderPass::opaque);
    rock.bindings = {{"NormalTexture", std::string("rock_b.dds")}, {"Specular", eawr::assets::Vec4f{0.5F, 0.25F, 0.0F, 0.0F}}};
    const auto rock_source = legacy::shader_source(rock);
    check(rejection(rock).empty() && rock_source && legacy::authored_binormals(rock) && legacy::receives_shadows(rock)
              && rock_source->find("facing >= 0.0 ? facing : -0.25 * facing") != std::string_view::npos
              && rock_source->find("2.0 * base.a * highlight") != std::string_view::npos
              && rock_source->find("light_scale") == std::string_view::npos
              && value_of<std::array<float, 3>>(legacy::uniforms(rock), "eawr_specular")[1] == 0.25F
              && legacy::terrain_mesh::bump_shader(RenderPass::transparent).empty(),
        "TerrainMeshBump lights both sides of a texel, masks its highlight by the base alpha and reads no light scale");
    legacy::terrain_mesh::BumpInputs rock_in;
    rock_in.base = {0.5F, 0.25F, 1.0F, 0.5F};
    rock_in.normal = {0.5F, 0.5F, 1.0F};
    rock_in.diffuse = {1.0F, 1.0F, 1.0F};
    rock_in.specular = {1.0F, 1.0F, 1.0F};
    rock_in.light_diffuse = {0.5F, 0.5F, 0.5F};
    rock_in.light_specular = {0.25F, 0.25F, 0.25F};
    rock_in.vertex_diffuse = {0.25F, 0.25F, 0.25F};
    rock_in.tangent_light = {0.0F, 0.0F, 1.0F};
    rock_in.tangent_half = {0.0F, 0.0F, 1.0F};
    check(legacy::terrain_mesh::reference_bump(rock_in)[0] == 2.0F * 0.5F * (0.5F + 0.25F) + 2.0F * 0.5F * 0.25F,
        "TerrainMeshBump facing the sun: 2 base (sun + fill) + 2 base alpha x highlight");
    rock_in.tangent_light = {0.0F, 0.0F, -1.0F};
    rock_in.tangent_half = {0.0F, 0.0F, -1.0F};
    check(legacy::terrain_mesh::reference_bump(rock_in)[0] == 2.0F * 0.5F * (0.25F * 0.5F + 0.25F),
        "TerrainMeshBump turned away: a quarter of the mirrored sun and no highlight");
    const auto ground = legacy::terrain_mesh::gloss_shader(RenderPass::opaque);
    std::string expected_ground(legacy::dx8_mesh::batch_mesh_gloss_shader(RenderPass::opaque));
    const std::string_view scaled = " * eawr_light_scale.rgb * eawr_unit_light_scale + eawr_emissive";
    expected_ground.replace(expected_ground.find(scaled), scaled.size(), " + eawr_emissive");
    const std::string_view lit_highlight = "+ eawr_vertex_specular * base.a";
    expected_ground.replace(expected_ground.find(lit_highlight), lit_highlight.size(), "+ 2.0 * eawr_vertex_specular * base.a");
    check(ground == expected_ground && legacy::terrain_mesh::gloss_shader(RenderPass::transparent).empty()
              && rejection(selector(legacy::terrain_mesh::gloss_family, RenderPass::opaque)).empty(),
        "TerrainMeshGloss is BatchMeshGloss with a doubled highlight and no light scale");
    // CEM-27: the bump colorize colour times a separate alpha map, cut out at 8/255.
    const auto& cut_family = legacy::mesh_bump_alpha_colorize::family;
    std::string expected_cut(legacy::bump_colorize::mesh_shader(RenderPass::opaque));
    const std::string_view base_line = "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;";
    expected_cut.insert(expected_cut.find(base_line) + base_line.size(),
        "\nuniform sampler2D AlphaTexture : filter_linear_mipmap, repeat_enable;");
    const std::string_view whole = "    vec3 stored_rgb = diffuse + specular;\n";
    expected_cut.replace(expected_cut.find(whole), whole.size(),
        "    float coverage = texture(AlphaTexture, UV).a;\n    // AlphaFunc GREATER with AlphaRef 8.\n"
        "    if (coverage <= 8.0 / 255.0) {\n        discard;\n    }\n    vec3 stored_rgb = coverage * (diffuse + specular);\n");
    check(cut_family.shader(RenderPass::opaque) == expected_cut && cut_family.shader(RenderPass::transparent).empty(),
        "MeshBumpAlphaColorize is MeshBumpColorize times its alpha map, cut out at 8/255");
    auto cut = selector(cut_family, RenderPass::opaque);
    cut.bindings = {{"NormalTexture", std::string("girder_n.dds")}, {"AlphaTexture", std::string("girder.dds")}};
    check(rejection(cut).empty() && legacy::binding_textures(cut).size() == 2 && legacy::authored_binormals(cut)
              && legacy::receives_shadows(cut),
        "MeshBumpAlphaColorize samples its normal and alpha maps on the authored tangent frame");
    // CEM-28: a constant glow in place of the sun's highlight.
    const auto& yard_family = legacy::fsa_mesh_glow::family;
    std::string expected_yard(legacy::dx8_mesh::batch_mesh_gloss_shader(RenderPass::opaque));
    const std::string_view sun_term = "eawr_specular * highlight * eawr_light_specular, 0.0, 1.0)";
    expected_yard.replace(expected_yard.find(sun_term), sun_term.size(), "eawr_specular, 0.0, 1.0)");
    auto yard = selector(yard_family, RenderPass::opaque);
    yard.bindings = {{"Specular", eawr::assets::Vec4f{0.5F, 0.25F, 0.0F, 0.0F}}, {"AlphaTexture", std::string("unread.dds")}};
    check(yard_family.shader(RenderPass::opaque) == expected_yard && yard_family.shader(RenderPass::transparent).empty()
              && rejection(yard).empty() && legacy::binding_textures(yard).empty()
              && value_of<std::array<float, 3>>(legacy::uniforms(yard), "eawr_specular")[1] == 0.25F,
        "FSAMeshGlow is BatchMeshGloss with a constant glow masked by the base alpha; its AlphaTexture is unread");
    for (const legacy::Family* reflect_family : {&legacy::mesh_bump_reflect_colorize::mesh_family,
             &legacy::mesh_bump_reflect_colorize::rskin_family}) {
        auto reflect = selector(*reflect_family, RenderPass::opaque);
        reflect.bindings = {{"NormalTexture", std::string("normal.dds")},
            {"Specular", eawr::assets::Vec4f{0.5F, 0.25F, 0.125F, 0.0F}},
            {"Colorization", eawr::assets::Vec4f{1.0F, 0.0F, 0.0F, 0.0F}}};
        const auto reflect_source = legacy::shader_source(reflect);
        check(rejection(reflect).empty() && reflect_source && legacy::reads_sky_cube(reflect)
                  && legacy::authored_binormals(reflect) && legacy::receives_shadows(reflect)
                  && reflect_source->find("uniform sampler2D eawr_sky_cube") != std::string_view::npos
                  && reflect_source->find("texture(eawr_sky_cube, eawr_sky_cube_uv(eawr_reflection)).rgb * normal_texel.a")
                      != std::string_view::npos
                  && reflect_source->find("eawr_light_specular") == std::string_view::npos
                  && reflect_source->find("eawr_light_scale.rgb * eawr_unit_light_scale)") == std::string_view::npos
                  && reflect_source->find("mix(base.rgb, colorization * base.rgb, base.a)") != std::string_view::npos
                  && value_of<std::array<float, 3>>(legacy::uniforms(reflect), "eawr_specular")[1] == 0.25F
                  && value_of<std::array<float, 3>>(legacy::uniforms(reflect), "eawr_colorization")[0] == 1.0F,
            std::string(reflect_family->program)
                + " lights as the bump colorize pair and reflects the sky cube scaled by Specular and normal alpha");
        check(reflect_family->shader(RenderPass::transparent).empty(), "the reflect pair is opaque only");
    }
    check(legacy::mesh_bump_reflect_colorize::mesh_shader(RenderPass::opaque).find("model_basis * normal_model")
                  != std::string_view::npos
              && legacy::mesh_bump_reflect_colorize::rskin_shader(RenderPass::opaque).find("frame_normal = normal_world")
                  != std::string_view::npos,
        "the mesh program frames the light on the object normal, the skinned program on the skinned world normal");
    // CEM-25: MeshBumpReflectColorize1 is the mesh program without the team colour (legacy #10772).
    const auto& untinted = legacy::mesh_bump_reflect_colorize::untinted_mesh_family;
    auto plain = selector(untinted, RenderPass::opaque);
    plain.bindings = {{"NormalTexture", std::string("normal.dds")},
        {"Colorization", eawr::assets::Vec4f{0.0F, 1.0F, 0.0F, 1.0F}}};
    const auto plain_source = legacy::shader_source(plain);
    check(rejection(plain).empty() && plain_source && legacy::reads_sky_cube(plain) && legacy::authored_binormals(plain)
              && legacy::receives_shadows(plain)
              && plain_source->find("vec3 surface = base.rgb;") != std::string_view::npos
              && plain_source->find("colorization * base.rgb") == std::string_view::npos
              && plain_source->find("texture(eawr_sky_cube, eawr_sky_cube_uv(eawr_reflection)).rgb * normal_texel.a")
                  != std::string_view::npos
              && plain_source->find("model_basis * normal_model") != std::string_view::npos,
          "MeshBumpReflectColorize1 lights and reflects as MeshBumpReflectColorize and leaves the base colour untinted");
    // The sky cube atlas (#8643; CEM-23): the engine-free reference holds the face table, and the adapter's GLSL repeats it.
    namespace cube = legacy::sky_cube;
    check(cube::atlas_width == 384 && cube::atlas_height == 256 && cube::face_edge == 128,
        "the sky cube is six 128-texel faces in a 3 x 2 atlas");
    for (std::size_t face = 0; face < cube::faces.size(); ++face) {
        const auto& view = cube::faces[face];
        const auto right = cube::right_of(view);
        check(cube::dot(view.forward, view.up) == 0.0F && cube::dot(right, view.forward) == 0.0F
                  && cube::dot(right, view.up) == 0.0F
                  && cube::dot(cube::cross(right, view.up), view.forward) == -1.0F,
            "each face basis is orthonormal and right-handed with the camera looking along -z of (right, up, -forward)");
        // The face centre and four points inside its image (half way to the corners; the corners themselves are ties
        // between faces) map back to the pixel they were rendered at.
        const auto centre = cube::locate(view.forward);
        check(centre.face == face && centre.u == 0.5F && centre.v == 0.5F, "a face's forward direction is its centre");
        for (const float x : {-1.0F, 1.0F}) {
            for (const float y : {-1.0F, 1.0F}) {
                const cube::Vec3 point{view.forward[0] + 0.5F * x * right[0] + 0.5F * y * view.up[0],
                    view.forward[1] + 0.5F * x * right[1] + 0.5F * y * view.up[1],
                    view.forward[2] + 0.5F * x * right[2] + 0.5F * y * view.up[2]};
                const auto at = cube::locate(point);
                check(at.face == face && at.u == 0.5F + 0.25F * x && at.v == 0.5F - 0.25F * y,
                    "a point right x / up y of a face's centre lands at column (x + 1) / 2, row (1 - y) / 2");
            }
        }
    }
    check(cube::locate({0.2F, 0.1F, -3.0F}).face == 5U && cube::locate({-2.0F, 1.0F, 1.0F}).face == 1U
              && cube::locate({0.0F, 5.0F, 4.0F}).face == 2U && cube::locate({0.0F, -5.0F, 4.0F}).face == 3U,
        "the major axis picks the face: -z, -x, +y, -y");
    check(cube::atlas_texel(0, 0, 0) == std::array<std::int32_t, 2>{0, 0}
              && cube::atlas_texel(4, 5, 6) == std::array<std::int32_t, 2>{128 + 5, 128 + 6}
              && cube::atlas_texel(5, 127, 127) == std::array<std::int32_t, 2>{2 * 128 + 127, 128 + 127},
        "face i is at atlas column i % 3, row i / 3");
    const std::string lookup(cube::glsl_lookup);
    check(lookup.find("up = vec3(0.0, 0.0, d.y >= 0.0 ? 1.0 : -1.0);") != std::string::npos
              && lookup.find("vec3 right = cross(forward, up);") != std::string::npos
              && lookup.find("0.5 - 0.5 * dot(d, up) * inverse_depth") != std::string::npos
              && lookup.find("clamp(tile, vec2(0.5 / 128.0), vec2(1.0 - 0.5 / 128.0))") != std::string::npos
              && lookup.find("vec2(mod(face, 3.0), floor(face / 3.0))") != std::string::npos,
        "the adapter lookup uses the reference's face basis, image orientation, half-texel inset and atlas layout");
    check(!legacy::reads_sky_cube(selector(legacy::mesh_bump_light::family, RenderPass::opaque))
              && !legacy::reads_sky_cube(selector(legacy::bump_colorize::mesh_family, RenderPass::opaque)),
        "a bump family without a reflection reads no sky cube");
    // CEM-29: the refinery glass is the sky cube along the reflection vector times the vertex colour and Color, added.
    namespace glass = legacy::mesh_additive_reflection;
    auto pane = selector(glass::family, RenderPass::transparent);
    check(value_of<std::array<float, 3>>(legacy::uniforms(pane), "eawr_color")[0] == 0.5F, "an unset glass Color is one half");
    pane.bindings = {{"Color", eawr::assets::Vec4f{0.25F, 0.5F, 1.0F, 0.0F}}};
    const auto pane_source = legacy::shader_source(pane);
    check(rejection(pane).empty() && pane_source && legacy::reads_sky_cube(pane) && !legacy::reads_effect_time(pane)
              && legacy::binding_textures(pane).empty() && glass::shader(RenderPass::opaque).empty()
              && value_of<std::array<float, 3>>(legacy::uniforms(pane), "eawr_color")[2] == 1.0F
              && pane_source->find("blend_add, depth_draw_never") != std::string_view::npos
              && pane_source->find("texture(eawr_sky_cube, eawr_sky_cube_uv(eawr_reflection)).rgb * eawr_tint") != std::string_view::npos
              && pane_source->find("vec2 eawr_sky_cube_uv(vec3 d)") != std::string_view::npos
              && pane_source->find("@") == std::string_view::npos
              && pane_source->find("light_scale") == std::string_view::npos,
          "the additive reflection samples only the sky cube and reads no light scale");
    check(glass::reference_added({0.5F, 0.5F, 0.5F}, {1.0F, 1.0F, 2.0F}, {0.5F, 1.0F, 1.0F}) == std::array<float, 3>{0.25F, 0.5F, 0.5F}
              && glass::reference_added({0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {1.0F, 1.0F, 1.0F}) == std::array<float, 3>{},
          "the tint is clamped before it scales the sky, and a black cube (every space scene) adds nothing");
    check(legacy::mesh_bump_reflect_colorize::reflection_vector({0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F})
              == std::array<float, 3>{0.0F, 0.0F, 1.0F}
              && legacy::mesh_bump_reflect_colorize::reflection_vector({0.6F, 0.0F, 0.8F}, {0.0F, 0.0F, 1.0F})
                  == std::array<float, 3>{-0.6F, 0.0F, 0.8F},
        "the reflection of the toward-eye vector about the normal: head-on returns the normal, a slant mirrors");
    legacy::mesh_bump_reflect_colorize::PixelInputs reflect_in;
    reflect_in.base = {0.5F, 0.5F, 0.5F, 0.0F};
    reflect_in.normal = {0.5F, 0.5F, 1.0F, 0.5F};
    reflect_in.colorization = {0.0F, 1.0F, 0.0F};
    reflect_in.diffuse = {1.0F, 1.0F, 1.0F};
    reflect_in.specular = {0.5F, 0.5F, 0.5F};
    reflect_in.light_diffuse = {1.0F, 1.0F, 1.0F};
    reflect_in.vertex_diffuse = {0.25F, 0.25F, 0.25F};
    reflect_in.tangent_light = {0.0F, 0.0F, 1.0F};
    reflect_in.sky = {0.5F, 0.5F, 0.5F};
    check(legacy::mesh_bump_reflect_colorize::reference_pixel(reflect_in)[0] == 2.0F * 0.5F * 1.25F + 0.5F * 0.5F * 0.5F,
        "reflect pixel: 2 x surface x (n.L light + vertex) + normal alpha x Specular x sky");
    reflect_in.base[3] = 1.0F;
    check(legacy::mesh_bump_reflect_colorize::reference_pixel(reflect_in)[0] == 2.0F * 0.0F * 1.25F + 0.125F
              && legacy::mesh_bump_reflect_colorize::reference_pixel(reflect_in)[1] == 2.0F * 0.5F * 1.25F + 0.125F,
        "base alpha selects the Colorization product: a pure green colorization zeroes red and green stays");
    reflect_in.sky = {0.0F, 0.0F, 0.0F};
    check(legacy::mesh_bump_reflect_colorize::reference_pixel(reflect_in)[1] == 2.0F * 0.5F * 1.25F,
        "a black sky cube adds nothing: the surface keeps the bump colorize look");
    auto heat = selector(legacy::mesh_heat::family, RenderPass::transparent);
    check(rejection(heat).empty() && legacy::unbound_sampler(heat, "DistortionTexture") == legacy::UnboundSampler::white,
        "MeshHeat without a DistortionTexture is admitted: retail's ps_1_1 stage reads an unset sampler as white (legacy #9684)");
    heat.bindings = {{"DistortionTexture", std::string("heat.dds")},
        {"UVScrollRate", eawr::assets::Vec4f{0.5F, -0.25F, 0.0F, 0.0F}}, {"eawr_effect_time", 3.0F}};
    const auto heat_source = legacy::shader_source(heat);
    const auto heat_uniforms = legacy::uniforms(heat);
    check(rejection(heat).empty() && heat_source && legacy::reads_effect_time(heat) && !legacy::receives_shadows(heat)
              && heat_source->find("UV + eawr_effect_time * eawr_uv_scroll_rate") != std::string_view::npos
              && heat_source->find("2.0 * (texture(DistortionTexture, eawr_scrolled_uv).xy - vec2(0.5))") != std::string_view::npos
              && heat_source->find("texture(eawr_scene, SCREEN_UV + weight * eawr_distortion_amount * distort).rgb")
                  != std::string_view::npos
              && heat_source->find("ALPHA = weight * min(length(distort), 1.0);") != std::string_view::npos
              && value_of<std::array<float, 2>>(heat_uniforms, "eawr_uv_scroll_rate")[1] == -0.25F
              && value_of<float>(heat_uniforms, "eawr_effect_time") == 3.0F
              && value_of<float>(heat_uniforms, "eawr_distortion_amount") == legacy::mesh_heat::distortion_amount
              && legacy::mesh_heat::shader(RenderPass::opaque).empty(),
        "MeshHeat is the transparent-only scrolling distortion sample of the scene copy, weighted by vertex alpha x offset magnitude");
    heat.bindings = {{"DistortionTexture", std::string("heat.dds")}};
    check(rejection(heat).empty() && !legacy::reads_effect_time(heat), "a zero scroll rate needs no per-tick clock write");
    heat.bindings = {{"DistortionTexture", eawr::assets::Vec4f{0.0F, 0.0F, 0.0F, 0.0F}}};
    check(!rejection(heat).empty(), "MeshHeat refuses a DistortionTexture bound as a value");
    const auto neutral = legacy::mesh_heat::reference_distortion({0.5F, 0.5F}, 1.0F);
    const auto pushed = legacy::mesh_heat::reference_distortion({1.0F, 0.0F}, 0.5F);
    check(neutral.offset[0] == 0.0F && neutral.offset[1] == 0.0F && neutral.weight == 0.0F
              && pushed.offset[0] == 0.5F * legacy::mesh_heat::distortion_amount
              && pushed.offset[1] == -0.5F * legacy::mesh_heat::distortion_amount
              && pushed.weight == 0.5F * 1.0F && legacy::mesh_heat::reference_distortion({1.0F, 0.5F}, 1.0F).weight == 1.0F
              && legacy::mesh_heat::reference_distortion({1.0F, 1.0F}, 0.0F).weight == 0.0F
              && legacy::mesh_heat::reference_distortion({1.0F, 0.5F}, 2.0F).weight == 1.0F
              && legacy::mesh_heat::reference_distortion({0.75F, 0.5F}, 1.0F).weight == 0.5F,
        "heat distortion: a neutral texel moves and blends nothing, red and green are a signed offset, the blend weight is the clamped vertex alpha x offset magnitude");
    // CEM-30: the mod-shipped alDefault. Its models author no texture, so the ps_1_1 stage reads white.
    auto plain_lit = selector(legacy::al_default::family, RenderPass::opaque);
    const auto plain_lit_source = legacy::shader_source(plain_lit);
    const auto plain_lit_defaults = legacy::uniforms(plain_lit);
    check(rejection(plain_lit).empty() && plain_lit_source && legacy::receives_shadows(plain_lit)
              && legacy::unbound_sampler(plain_lit, "m_diffuseTexture") == legacy::UnboundSampler::white
              && plain_lit_source->find("texel.rgb * eawr_vertex_diffuse + texel.a * eawr_vertex_specular")
                  != std::string_view::npos
              && plain_lit_source->find("texture(BaseTexture") == std::string_view::npos
              && plain_lit_source->find("light_scale") == std::string_view::npos
              && legacy::al_default::shader(RenderPass::transparent).empty()
              && value_of<std::array<float, 3>>(plain_lit_defaults, "eawr_diffuse")[1] == 0.8F
              && value_of<std::array<float, 3>>(plain_lit_defaults, "eawr_specular")[1] == 1.0F
              && value_of<float>(plain_lit_defaults, "eawr_shininess") == 32.0F,
        "alDefault with nothing authored is admitted, opaque, reads white for its texture and keeps the effect defaults");
    plain_lit.bindings = {{"m_materialDiffuse", eawr::assets::Vec4f{0.25F, 0.5F, 0.75F, 1.0F}}, {"m_shininess", 8.0F},
        {"m_diffuseTexture", std::string("plate.dds")}, {"DiffuseColor", eawr::assets::Vec4f{1.0F, 0.0F, 0.0F, 1.0F}}};
    check(rejection(plain_lit).empty()
              && value_of<std::array<float, 3>>(legacy::uniforms(plain_lit), "eawr_diffuse")[2] == 0.75F
              && value_of<float>(legacy::uniforms(plain_lit), "eawr_shininess") == 8.0F,
        "alDefault reads its authored material and ignores a parameter the effect does not declare");
    plain_lit.bindings = {{"m_shininess", std::string("plate.dds")}};
    check(!rejection(plain_lit).empty(), "alDefault refuses a shininess bound as a texture");
    legacy::al_default::Inputs plain_in;
    plain_in.ambient = {0.25F, 0.25F, 0.25F};
    plain_in.light_diffuse = {0.5F, 0.5F, 4.0F};
    plain_in.light_specular = {1.0F, 1.0F, 1.0F};
    plain_in.n_dot_l = 0.5F;
    check(near(legacy::al_default::reference_pixel(plain_in)[0], 0.8F * (0.25F + 0.25F))
              && legacy::al_default::reference_pixel(plain_in)[2] == 1.0F,
        "alDefault: white texel x clamped (material diffuse x (ambient + sun x n.L)), not doubled as the hull effects are");
    plain_in.n_dot_l = -0.5F;
    check(near(legacy::al_default::reference_pixel(plain_in)[0], 0.8F * 0.25F), "alDefault: a face away from the sun keeps the ambient");
    plain_in.r_dot_v = 1.0F;
    plain_in.texel = {0.5F, 0.5F, 0.5F, 0.25F};
    check(near(legacy::al_default::reference_pixel(plain_in)[0], 0.5F * 0.2F + 0.25F),
        "alDefault: the texture alpha masks the highlight");
    // CEM-31: the mod-shipped stargate3, a rippling picture with a second picture added where the face looks toward a lamp.
    auto rippling = selector(legacy::stargate3::family, RenderPass::opaque);
    const auto rippling_source = legacy::shader_source(rippling);
    const auto rippling_defaults = legacy::uniforms(rippling);
    check(rejection(rippling).empty() && rippling_source && !legacy::samples_base_texture(rippling)
              && legacy::samples_base_texture(alpha_scroll) && rippling_source->find("texture(BaseTexture") == std::string_view::npos
              && rippling_source->find("light_scale") == std::string_view::npos
              && legacy::stargate3::shader(RenderPass::transparent).empty()
              && value_of<float>(rippling_defaults, "eawr_picture_tiling") == 0.1F
              && value_of<float>(rippling_defaults, "eawr_ripple_tiling") == 0.01F
              && value_of<std::array<float, 3>>(rippling_defaults, "eawr_lamp_offset") == std::array<float, 3>{100.0F, 100.0F, -100.0F}
              && value_of<std::array<float, 3>>(rippling_defaults, "eawr_lamp_colour") == std::array<float, 3>{1.0F, 1.0F, 1.0F},
        "stargate3 with nothing authored is admitted, opaque, needs no base texture and keeps the effect defaults");
    rippling.bindings = {{"UIConst_5540", 2.0F}, {"UIConst_798", 1.0F}, {"UIConst_6552", 0.5F}, {"UIConst_9674", 0.25F},
        {"light1Color", 0.0F}, {"light1Pos", eawr::assets::Vec3f{1.0F, 2.0F, 3.0F}}, {"TextureMap_8490", std::string("sea.dds")}};
    const auto rippling_authored = legacy::uniforms(rippling);
    check(rejection(rippling).empty() && legacy::reads_effect_time(rippling)
              && value_of<float>(rippling_authored, "eawr_picture_tiling") == 2.0F
              && value_of<std::array<float, 3>>(rippling_authored, "eawr_lamp_offset") == std::array<float, 3>{1.0F, 3.0F, -2.0F}
              && value_of<std::array<float, 3>>(rippling_authored, "eawr_lamp_colour") == std::array<float, 3>{1.0F, 1.0F, 1.0F},
        "S-35: one number authored for the four-component lamp colour is a short write, so the declared white stays");
    rippling.bindings = {{"light1Color", eawr::assets::Vec3f{0.0F, 0.0F, 0.0F}}};
    check(rejection(rippling).empty() && value_of<std::array<float, 3>>(legacy::uniforms(rippling), "eawr_lamp_colour")[0] == 1.0F,
        "S-35: three components are a short write too");
    rippling.bindings = {{"light1Color", eawr::assets::Vec4f{0.5F, 0.25F, 0.0F, 1.0F}}, {"UIConst_6552", 0.0F}};
    check(rejection(rippling).empty() && !legacy::reads_effect_time(rippling)
              && value_of<std::array<float, 3>>(legacy::uniforms(rippling), "eawr_lamp_colour") == std::array<float, 3>{0.5F, 0.25F, 0.0F},
        "a full lamp colour is read, and a ripple that does not turn needs no clock");
    rippling.bindings = {{"eawr_mesh_origin", eawr::assets::Vec3f{1.0F, 2.0F, 3.0F}}};
    check(rejection(rippling).empty() && legacy::measures_from_mesh_origin(rippling) && !legacy::measures_from_mesh_origin(alpha_scroll)
              && value_of<std::array<float, 3>>(legacy::uniforms(rippling), "eawr_mesh_origin") == std::array<float, 3>{1.0F, 3.0F, -2.0F},
        "stargate3 measures its lamp from the mesh origin a route passes, turned to render axes");
    rippling.bindings = {{"light1Color", std::string("sea.dds")}};
    check(!rejection(rippling).empty(), "stargate3 refuses a lamp colour bound as a texture");
    const auto quarter_turn = legacy::stargate3::reference_ripple_uv({0.5F, 0.25F}, 2.0F, 0.5F, 3.14159265F);
    check(near(quarter_turn[0], -0.5F) && near(quarter_turn[1], 1.0F),
        "stargate3 tiles the ripple coordinate and turns it about the origin by time x spin radians");
    const auto flat = legacy::stargate3::reference_picture_uv({0.5F, 0.25F}, 2.0F, {0.5F, 0.5F, 1.0F}, 0.25F);
    const auto tilted = legacy::stargate3::reference_picture_uv({0.5F, 0.25F}, 2.0F, {1.0F, 0.5F, 0.5F}, 0.25F);
    check(near(flat[0], 1.0F) && near(flat[1], 0.5F) && near(tilted[0], 1.25F) && near(tilted[1], 0.5F),
        "stargate3 moves the picture by the unit ripple normal x strength; a flat ripple moves nothing");
    check(near(legacy::stargate3::reference_pixel({0.5F, 0.5F, 0.5F}, {0.25F, 0.75F, 0.25F}, {1.0F, 1.0F, 0.0F}, 1.0F)[0], 0.75F)
              && legacy::stargate3::reference_pixel({0.5F, 0.5F, 0.5F}, {0.25F, 0.75F, 0.25F}, {1.0F, 1.0F, 0.0F}, 1.0F)[1] == 1.0F
              && near(legacy::stargate3::reference_pixel({0.5F, 0.5F, 0.5F}, {0.25F, 0.75F, 0.25F}, {1.0F, 1.0F, 1.0F}, -1.0F)[1], 0.5F),
        "stargate3 adds the second picture only on a face toward the lamp and clamps the sum");
    // NBE-01..07: the nebula effect on an ordinary object.
    auto nebula = selector(legacy::nebula::family, RenderPass::transparent);
    const auto nebula_source = legacy::shader_source(nebula);
    const auto nebula_defaults = legacy::uniforms(nebula);
    check(rejection(nebula).empty() && nebula_source && !legacy::receives_shadows(nebula)
              && nebula_source->find("blend_add, depth_draw_never, depth_test_default, cull_disabled;") != std::string_view::npos
              && nebula_source->find("ALPHA") == std::string_view::npos && nebula_source->find("COLOR.a") == std::string_view::npos
              && value_of<std::array<float, 2>>(nebula_defaults, "eawr_uv_scroll_rate") == std::array<float, 2>{0.0F, 0.0F}
              && value_of<float>(nebula_defaults, "eawr_distortion_scale") == 25.0F
              && value_of<float>(nebula_defaults, "eawr_wave_place") == 0.002F
              && value_of<float>(nebula_defaults, "eawr_wave_time") == 0.05F
              && value_of<float>(nebula_defaults, "eawr_effect_time") == 0.0F && legacy::reads_effect_time(nebula),
        "NBE-01/02: added on both sides without depth writes, no alpha, and the effect's defaults for unset values");
    nebula.bindings = {{"BaseTexture", std::string("shell.tga")}, {"UVScrollRate", eawr::assets::Vec4f{0.0F, 0.0F, 7.0F, 9.0F}},
        {"DistortionScale", 1.5F}, {"SFreq", 5.0F}, {"TFreq", 0.0F}};
    check(rejection(nebula).empty() && !legacy::reads_effect_time(nebula)
              && value_of<float>(legacy::uniforms(nebula), "eawr_distortion_scale") == 1.5F
              && value_of<float>(legacy::uniforms(nebula), "eawr_wave_place") == 5.0F,
        "NBE-03: a wave that does not run with time and a texture that stands still need no clock");
    nebula.bindings[4].value = 0.5F;
    check(legacy::reads_effect_time(nebula), "NBE-03: a running wave reads the clock");
    nebula.bindings[2].value = 0.0F;
    check(!legacy::reads_effect_time(nebula), "NBE-03: a wave without size needs no clock");
    nebula.bindings[1].value = eawr::assets::Vec4f{0.0F, 0.25F, 0.0F, 0.0F};
    check(legacy::reads_effect_time(nebula), "NBE-05: a scrolling texture reads the clock");
    nebula.bindings[2].value = eawr::assets::Vec4f{1.0F, 1.0F, 1.0F, 1.0F};
    check(!rejection(nebula).empty(), "NBE-02: a wave size bound as a vector is refused");
    const auto shell_front = legacy::nebula::reference_tint({0.25F, 0.5F, 0.125F}, {1.0F, 1.0F, 2.0F, 0.5F}, 1.0F);
    const auto shell_back = legacy::nebula::reference_tint({0.25F, 0.5F, 0.125F}, {1.0F, 1.0F, 2.0F, 0.5F}, -1.0F);
    const auto shell_rim = legacy::nebula::reference_tint({1.0F, 1.0F, 1.0F}, {1.0F, 1.0F, 1.0F, 1.0F}, 0.0F);
    check(near(shell_front[0], 0.2625F) && near(shell_front[1], 0.525F) && near(shell_front[2], 0.2625F) && shell_back == shell_front
              && near(shell_rim[0], 0.1F)
              && legacy::nebula::reference_tint({1.0F, 1.0F, 1.0F}, {1.0F, 1.0F, 1.0F, 1.0F}, 1.0F)[0] == 1.0F,
        "NBE-04: 2.1 at the front and the back, a tenth at the rim, scaled by the light scale and its alpha, held to one");
    check(near(legacy::nebula::reference_wave(0.0F, 25.0F, 0.0F, 0.0F, 9.0F), 0.0F)
              && near(legacy::nebula::reference_wave(50.0F, 2.0F, 0.005F, 0.0F, 0.0F), 2.0F, 1.0e-3F)
              && near(legacy::nebula::reference_wave(0.0F, 2.0F, 0.005F, 0.5F, 1.5F), -2.0F, 1.0e-3F),
        "NBE-03: the wave runs over the map and over time, and a wave with no frequency moves nothing");
    auto skin_alpha = selector(legacy::rskin::alpha_family, RenderPass::transparent);
    skin_alpha.bindings = {{"Diffuse", eawr::assets::Vec4f{0.25F, 0.5F, 0.75F, 0.375F}}};
    check(rejection(skin_alpha).empty()
              && value_of<std::array<float, 4>>(legacy::uniforms(skin_alpha), "eawr_diffuse")[3] == 0.375F
              && !legacy::reads_effect_time(skin_alpha), "skinned alpha preserves authored material alpha");
    auto shield = selector(legacy::mesh_shield::family, RenderPass::transparent);
    check(!rejection(shield).empty(), "compiled shield diagnoses absent required texture bindings");
    shield.bindings = {{"BaseTexture", std::string("energy.tga")},
        {"WaveTexture", std::string("wave.tga")}, {"DistortionTexture", std::string("distortion.tga")}};
    check(rejection(shield).empty() && legacy::reads_effect_time(shield),
        "compiled shield has its three samplers and default scrolling subscribes to the scene clock");
    for (const std::string_view rate : {"BaseUVScrollRate", "WaveUVScrollRate", "DistortUVScrollRate"}) {
        shield.bindings.push_back({std::string(rate), 0.0F});
    }
    check(!legacy::reads_effect_time(shield), "three zero scroll rates require no clock writes");
    shield.bindings[2].value = 0.5F;
    check(!rejection(shield).empty(), "compiled shield rejects a scalar distortion sampler");
    {
        const std::array<float, 3> authored{0.0F, 0.0F, 1.0F};
        const std::array<float, 3> rotated{1.0F, 0.0F, 0.0F};
        check(legacy::upload_normal(legacy::AuthoredNormal::channel_and_normal, authored, rotated) == authored
                  && legacy::upload_normal(legacy::AuthoredNormal::channel, authored, rotated) == rotated
                  && legacy::upload_normal(legacy::AuthoredNormal::empty_channel, authored, rotated) == rotated
                  && legacy::upload_normal(legacy::AuthoredNormal::unread, authored, rotated) == rotated,
            "a bone-space-normal family uploads the authored normal, every other family the bind-space one");
    }
    {
        // 8308: the shield family carries the authored normal in its own vertex channel (skinning cannot rotate it).
        const auto channel = legacy::authored_normal_channel({0.0F, -2.0F, 0.0F});
        check(channel[0] == 0.0F && channel[1] == -1.0F && channel[2] == 0.0F,
            "the authored normal channel holds the unit authored normal");
        const auto none = legacy::authored_normal_channel({0.0F, 0.0F, 0.0F});
        check(none[0] == 0.0F && none[1] == 0.0F && none[2] == 0.0F, "a zero normal stays zero in the channel");
        check(legacy::carries_custom0(shield) && legacy::carries_custom0(false, legacy::AuthoredNormal::channel_and_normal)
                  && legacy::carries_custom0(false, legacy::AuthoredNormal::channel)
                  && legacy::carries_custom0(false, legacy::AuthoredNormal::empty_channel)
                  && legacy::carries_custom0(true, legacy::AuthoredNormal::unread)
                  && !legacy::carries_custom0(false, legacy::AuthoredNormal::unread),
            "a bone-space-normal family uploads the CUSTOM0 channel");
        bool exclusive = true;
        for (const legacy::Family& family : legacy::families) exclusive = exclusive
            && int{family.authored_binormals} + int{family.bone_space_normals} + int{family.stored_light_normals} <= 1;
        check(exclusive, "no family uses CUSTOM0 for both the binormal and the authored normal");
        const std::string_view source = legacy::mesh_shield::source;
        check(source.find("CUSTOM0.y + eawr_edge_brightness") != std::string_view::npos
                  && source.find("NORMAL.y") == std::string_view::npos,
            "the shield edge term reads the carried normal, not the skinned one");
        check(source.find("instance uniform float eawr_distance_fade = 1.0") != std::string_view::npos
                  && source.find("eawr_vertex_color * eawr_distance_fade") != std::string_view::npos
                  && source.find("eawr_unit_light_scale") == std::string_view::npos,
            "the shield colour takes the galactic distance fade through its own channel and still ignores the light scale");
    }
    check(legacy::authored_normal(shield) == legacy::AuthoredNormal::channel_and_normal
              && legacy::authored_normal(selector(legacy::mesh_shield::farseer_family, RenderPass::transparent)) == legacy::AuthoredNormal::unread,
        "the shield edge term reads the normal in the mesh's authored space; the rim family reads the uploaded one");
    auto farseer = selector(legacy::mesh_shield::farseer_family, RenderPass::transparent);
    farseer.bindings = {{"Atmosphere", eawr::assets::Vec4f{0.1F, 0.2F, 0.3F, 0.5F}},
        {"AtmospherePower", 2.0F}};
    check(rejection(farseer).empty() && !legacy::reads_effect_time(farseer)
              && legacy::binding_textures(farseer).empty(), "texture-free rim has no scene-clock input");
    auto planet = selector(legacy::planet_deathstar::family, RenderPass::opaque);
    for (const std::string_view name : {"BaseTexture", "NormalTexture", "CloudTexture", "CloudNormalTexture"}) {
        check(legacy::planet_deathstar::source.find(std::string("uniform sampler2D ") + std::string(name)
                  + " : filter_linear_mipmap_anisotropic, repeat_enable;") != std::string_view::npos,
            "planet samplers use viewport-controlled anisotropy");
    }
    check(rejection(planet).empty(), "an unset auxiliary texture never leaves the planet undrawn (UMT-03)");
    planet.bindings = {{"NormalTexture", std::string("normal.tga")},
        {"CloudTexture", std::string("cloud.tga")}, {"CloudNormalTexture", std::string("cloud-normal.tga")}};
    check(rejection(planet).empty() && legacy::reads_effect_time(planet),
        "Death Star defaults to a scrolling cloud layer with distinct sampler bindings");
    planet.bindings.push_back({"CloudScrollRate", 0.0F});
    check(!legacy::reads_effect_time(planet), "zero cloud scroll requires no effect-clock writes");
    planet.bindings.back().value = std::string("invalid.tga");
    check(!rejection(planet).empty(), "cloud scroll is a finite scalar rather than a sampler");
    // CEM-12G: the values are what the system effect library handed the original's program for this colour.
    const auto atmosphere = [&planet](const eawr::assets::Vec4f& authored) {
        planet.bindings = {{"Atmosphere", authored}};
        return value_of<std::array<float, 4>>(legacy::uniforms(planet), "eawr_atmosphere_light");
    };
    const auto near_to = [](const float left, const float right) { return std::fabs(left - right) < 0.000002F; };
    const auto one_zero = atmosphere({0.0F, 0.431373F, 0.32549F, 0.5F});
    check(one_zero[0] == 1.0F && near_to(one_zero[1], 0.157281F) && near_to(one_zero[2], 0.084641F) && one_zero[3] == 0.5F,
        "a zero in the atmosphere colour counts as full strength; the alpha keeps its value");
    const auto smallest = atmosphere({0.000001F, -0.5F, -0.0F, 1.0F});
    check(near_to(smallest[0], 0.0F) && near_to(smallest[1], 0.217638F) && smallest[2] == 1.0F,
        "a value just above zero is nothing, the sign plays no part, and minus zero is zero");
    planet.bindings = {};
    // CEM-12H: the backdrop's planet has no fill lights; the scene that owns it says so.
    auto backdrop = planet;
    backdrop.bindings.push_back({std::string(legacy::planet_deathstar::backdrop_binding), 1.0F});
    check(value_of<float>(legacy::uniforms(planet), "eawr_backdrop") == 0.0F && value_of<float>(legacy::uniforms(backdrop), "eawr_backdrop") == 1.0F
              && rejection(backdrop).empty()
              && legacy::planet_deathstar::source.find("irradiance = mix(irradiance, eawr_light_ambient, eawr_backdrop);") != std::string_view::npos,
        "Planet_Deathstar replaces the fill lights by the ambient colour in a battle's backdrop only");
    check(value_of<std::array<float, 4>>(legacy::uniforms(planet), "eawr_atmosphere_light") == std::array{1.0F, 1.0F, 1.0F, 1.0F},
        "a planet without the parameter has the declared default, three zeros");
    for (const legacy::Family* family : {&legacy::galactic_closeup::body_family,
             &legacy::galactic_closeup::lights_family}) {
        auto closeup = selector(*family, admitted_pass(*family));
        check(!rejection(closeup).empty(), "closeup families refuse absent auxiliary textures");
        for (const auto& texture : family->binding_textures)
            closeup.bindings.push_back({std::string(texture.name), std::string("invented.tga")});
        check(rejection(closeup).empty() && legacy::reads_effect_time(closeup),
            "closeup families admit complete textures and the default cloud clock");
        closeup.bindings.push_back({"CloudScrollRate", 0.0F});
        check(!legacy::reads_effect_time(closeup), "stationary closeup clouds need no clock writes");
        closeup.bindings.back().value = -0.75F;
        check(legacy::reads_effect_time(closeup), "authored negative cloud rates remain animated");
        closeup.bindings.push_back({"CloudVisibility", std::string("invalid.tga")});
        check(!rejection(closeup).empty(), "closeup cloud visibility rejects a sampler-shaped value");
    }
    const auto& offset = legacy::mesh_additive_offset::shader_source;
    check(offset.find("render_mode unshaded, fog_disabled, blend_add, depth_draw_never,") != std::string_view::npos
            && offset.find("eawr_offset_uv = UV + (eawr_unit_hologram_fill < 0.0 ? eawr_uv_offset : vec2(0.0, eawr_unit_hologram_fill * 0.5));")
                != std::string_view::npos
            && offset.find("instance uniform vec4 eawr_unit_hologram = vec4(0.0, 0.0, 0.0, -1.0);") != std::string_view::npos
            && offset.find("(eawr_unit_hologram.a < 0.0 ? eawr_color : eawr_unit_hologram.rgb)") != std::string_view::npos
            && offset.find("eawr_effect_time") == std::string_view::npos,
        "MeshAdditiveOffset offsets the first UV with no time term and takes the capture hologram colour and fill (#9390)");
    const auto& solid = legacy::mesh_solid_color::shader_source;
    check(solid.find("render_mode unshaded, fog_disabled, depth_draw_never, depth_test_default, cull_back;")
                != std::string_view::npos
            && solid.find("blend_") == std::string_view::npos
            && solid.find("texture(") == std::string_view::npos
            && solid.find("clamp(eawr_color, 0.0, 1.0)") != std::string_view::npos,
        "MeshSolidColor replaces the target with the saturated colour, samples nothing and writes no depth");
    const auto& colorize = legacy::mesh_gloss_colorize::shader_source;
    check(colorize.find("render_mode unshaded, fog_disabled, depth_draw_always, depth_test_default, cull_back;")
                != std::string_view::npos
            && colorize.find("pow(max(dot(normal_world, half_direction), 0.0), 16.0)") != std::string_view::npos
            && colorize.find("mix(base_sample.rgb, colorization * base_sample.rgb, base_sample.a)")
                != std::string_view::npos
            && colorize.find("2.0 * eawr_vertex_diffuse.rgb * surface + eawr_vertex_specular * gloss")
                != std::string_view::npos
            && colorize.find("uniform sampler2D GlossTexture") != std::string_view::npos,
        "MeshGlossColorize colorizes before MeshGloss lighting and gates specular by gloss red");
    check(legacy::rskin::gloss_colorize_family.shader(RenderPass::opaque) == colorize,
        "RSkinGlossColorize draws with MeshGlossColorize's program (MGL-04)");
}

void selector_contracts() {
    for (const legacy::Family& family : legacy::registry()) {
        const std::string name(family.program);
        const RenderPass pass = admitted_pass(family);
        MaterialDescription exact = admissible(family, pass);
        if (family.program == "MeshShield.fxo") {
            exact.bindings = {{"BaseTexture", std::string("energy.tga")},
                {"WaveTexture", std::string("wave.tga")}, {"DistortionTexture", std::string("distortion.tga")}};
        }
        if (family.program == "MeshBumpSpecGlowColorize.fx") {
            exact.bindings.push_back({"SpecularTexture", std::string("specular.tga")});
        }
        if (family.program == "Planet_Deathstar.fx" || family.program == "Planet_Shim_Closeup.fx") {
            exact.bindings.push_back({"CloudTexture", std::string("cloud.tga")});
            exact.bindings.push_back({"CloudNormalTexture", std::string("cloud-normal.tga")});
        }
        if (family.program == "MeshAdditive_CityLights_Closeup.fx")
            exact.bindings.push_back({"CloudTexture", std::string("cloud.tga")});
        check(rejection(exact).empty(), name + " exact selector validates with its minimal bindings");
        check(legacy::shader_source(exact).has_value(), name + " exact selector selects its adapter source");

        MaterialDescription changed = exact;
        // A technique the program has neither as an original row nor as a family.
        for (const std::string_view candidate : {"t1", "sph_t0", "sph_t1", "sph_t3"}) {
            if (supported_techniques(family.program).find("'" + std::string(candidate) + "'") == std::string::npos) {
                changed.technique = std::string(candidate);
                break;
            }
        }
        const std::string technique = rejection(changed);
        check(technique == "EAWR-RENDER-0001 legacy material family '" + name + "' has no Godot adapter for"
                " technique '" + changed.technique + "' (supported: " + supported_techniques(family.program) + ")",
            name + " fixed-function technique fails closed naming the supported technique");
        check(!legacy::shader_source(changed), name + " upload selection is independently exhaustive (technique)");

        changed = exact;
        changed.pass_name = std::string(family.technique) + "_p1";
        check(rejection(changed).find("has no Godot adapter for pass '" + changed.pass_name + "'") != std::string::npos,
            name + " other pass name fails closed");
        check(!legacy::shader_source(changed), name + " upload selection is independently exhaustive (pass name)");

        for (const RenderPass other : {RenderPass::opaque, RenderPass::alpha_tested, RenderPass::transparent,
                 RenderPass::post}) {
            if (legacy::admits_pass(family, other)) continue;
            changed = exact;
            changed.pass = other;
            check(rejection(changed) == "EAWR-RENDER-0001 legacy material family '" + name
                    + "' cannot draw in the " + std::string(presentation::to_string(other)) + " render pass",
                name + " rejects a render pass its adapter lacks");
            check(!legacy::shader_source(changed), name + " upload selection rejects that render pass too");
        }

        changed = exact;
        changed.route = presentation::MaterialRoute::modern_spatial;
        check(!presentation::validate_material(changed), name + " selectors are not a modern route");
        check(!legacy::shader_source(changed), name + " source is legacy-route only");
    }
    for (const std::string_view unknown : {"default.fx", "meshadditive.fx",
             "Planet.fx", "Nebula.fxo", "TerrainRenderBump.fx", "MeshShadowVolume.fx"}) {
        MaterialDescription material = selector(legacy::registry()[0], RenderPass::transparent);
        material.program = std::string(unknown);
        check(rejection(material) == "EAWR-RENDER-0001 unknown legacy material family '" + std::string(unknown)
                + "' has no implemented Godot adapter",
            std::string(unknown) + " stays an unknown legacy family");
    }
}


} // namespace legacy_family_test_support
