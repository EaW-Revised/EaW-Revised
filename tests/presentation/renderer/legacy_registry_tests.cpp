#include "legacy_family_support.hpp"

#include <array>
#include <cstddef>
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
constexpr std::array<std::pair<std::string_view, std::string_view>, 9> original_selectors{{
    {"MeshGloss.fx", "sph_t0"}, {"MeshAlpha.fx", "sph_t1"}, {"MeshAlphaGloss.fx", "sph_t1"},
    {"BatchMeshAlpha.fx", "sph_t1"}, {"BatchMeshGloss.fx", "sph_t1"}, {"MeshBumpColorize.fx", "t0"},
    {"RSkinBumpColorize.fx", "sph_t0"}, {"RSkinGloss.fx", "sph_t1"}, {"RSkinGlossColorize.fx", "sph_t0"}}};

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

void registry_contracts() {
    {
        // A translated program has no registered family; its own flag asks the upload for the CUSTOM0 binormal.
        MaterialDescription translated;
        translated.route = presentation::MaterialRoute::modern_spatial;
        translated.program = "shader_type spatial;";
        check(!legacy::authored_binormals(translated) && !legacy::carries_custom0(translated),
            "a translated program that reads no binormal carries no CUSTOM0 channel");
        translated.authored_binormals = true;
        check(legacy::authored_binormals(translated) && legacy::carries_custom0(translated)
            && !legacy::bone_space_normals(translated), "a translated program that reads the binormal carries CUSTOM0");
    }
    const auto registry = legacy::registry();
    check(registry.size() == 31,
        "the registry includes skinned families and the missing-effect placeholder");
    const std::vector<std::tuple<std::string_view, std::string_view, std::string_view, bool, bool, bool>> expected{
        {"MeshAdditive.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditiveOffset.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditiveVColor.fx", "t0", "t0_p0", false, true, false},
        {"MeshSolidColor.fx", "t0", "t0_p0", true, false, false},
        {"MeshGlossColorize.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"Tree.fx", "sph_t1", "sph_t1_p0", true, false, true},
        {"Grass.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"MeshBumpColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinBumpColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"BatchMeshGloss.fx", "sph_t0", "sph_t0_p0", true, false, true},
        {"BatchMeshAlpha.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"MeshAlphaGloss.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"eawr_missing_effect", "fallback", "opaque", true, false, true},
        {"MeshAdditive2x.fx", "t0", "t0_p0", false, true, false},
        {"MeshBumpSpecGlowColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinAdditive.fx", "t0", "t0_p0", false, true, false},
        {"RSkinAlpha.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"MeshShield.fxo", "t0", "t0_p0", false, true, false},
        {"MeshShieldFarseer.fxo", "sph_t3", "sph_t3_p0", false, true, false},
        {"Planet_Deathstar.fx", "sph_t3", "sph_t3_p0", true, false, true},
        {"Planet_Shim_Closeup.fx", "sph_t3", "sph_t3_p0", true, false, true},
        {"MeshAdditive_CityLights_Closeup.fx", "t0", "t0_p0", false, true, false},
        {"MeshAlphaScroll.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"RSkinAlphaGloss.fx", "sph_t0", "sph_t0_p0", false, true, true},
        {"MeshGlow.fx", "sph_t0", "sph_t0_p0", true, false, false},
        {"MeshBumpLight.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshBumpReflectColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"RSkinBumpReflectColorize.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshBumpReflectColorize1.fx", "sph_t2", "sph_t2_p0", true, false, true},
        {"MeshHeat.fx", "t0", "t0_p0", false, true, false},
        {"MeshAdditive.fx", "t0_anisotropic", "t0_p0", false, true, false},
    };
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
    }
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
             "alDefault.fx", "Planet.fx", "Nebula.fx", "TerrainMeshBump.fx"}) {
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
    check(legacy::uniforms(original).empty(), "original selectors get no legacy/ uniforms");
    auto missing = selector(legacy::missing_effect::family, RenderPass::opaque);
    missing.bindings.push_back({"Color", eawr::assets::Vec4f{1.0F, 0.0F, 1.0F, 0.0F}});
    missing.bindings.push_back({"BaseTexture", std::string("invented-not-loaded.dds")});
    const auto fallback_uniforms = legacy::uniforms(missing);
    check(fallback_uniforms.size() == 1
              && std::get<std::array<float, 3>>(fallback_uniforms[0].value) == std::array<float, 3>{0.0F, 1.0F, 0.0F},
          "ALDEFAULT-01 uses green independently of authored colour, alpha and texture names");
}

// EAWR-RENDER-0009: the depth range handed to Godot.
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
        // Grass draws its engine-billboarded cards as authored, so both sides.
        const std::string_view cull = (family.program == "Grass.fx" || family.program == "MeshShield.fxo")
            ? "cull_disabled" : "cull_back";
        check(source.find(cull) != std::string::npos && source.find("depth_test_default") != std::string::npos,
            name + " keeps the renderer-baseline cull (Grass: none) and depth test");
        const bool lit = source.find("eawr_sph_r") != std::string::npos
            || source.find("eawr_sph_fill_r") != std::string::npos;
        check((lit || family.program == legacy::missing_effect::family.program) == family.receives_shadows,
            name + " receives shadows for engine lighting or the sourced missing-effect placeholder");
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
              && mesh_glow_source->find("2.0 * texture(BaseTexture, UV).rgb * eawr_vertex_color * eawr_distortion_scale")
                  != std::string_view::npos
              && value_of<float>(legacy::uniforms(mesh_glow_mat), "eawr_distortion_scale") == 0.5F
              && !legacy::receives_shadows(mesh_glow_mat),
        "MeshGlow is the unlit opaque 2 x base x light scale x DistortionScale pass");
    check(legacy::mesh_glow::reference_pixel({0.25F, 0.5F, 1.0F}, {1.0F, 1.0F, 1.0F}, 1.0F)[0] == 0.5F
              && legacy::mesh_glow::reference_pixel({0.75F, 0.5F, 1.0F}, {1.0F, 1.0F, 1.0F}, 1.0F)[0] == 1.0F,
        "MeshGlow saturates at the 8-bit target");
    auto bump_light = selector(legacy::mesh_bump_light::family, RenderPass::opaque);
    bump_light.bindings = {{"NormalTexture", std::string("normal.dds")}, {"Specular", eawr::assets::Vec4f{0.5F, 0.5F, 0.5F, 0.0F}}};
    const auto bump_light_source = legacy::shader_source(bump_light);
    check(rejection(bump_light).empty() && bump_light_source
              && bump_light_source->find("base.rgb * (1.0 + 5.0 * base.a)") != std::string_view::npos
              && bump_light_source->find("normal_texel.a * eawr_vertex_specular") != std::string_view::npos
              && legacy::authored_binormals(bump_light)
              && value_of<std::array<float, 3>>(legacy::uniforms(bump_light), "eawr_specular")[0] == 0.5F,
        "MeshBumpLight lights base x (1 + 5 alpha) with the sun per pixel and the specular per vertex");
    legacy::mesh_bump_light::PixelInputs light_in;
    light_in.base = {0.5F, 0.5F, 0.5F, 0.2F};
    light_in.normal = {0.5F, 0.5F, 1.0F, 1.0F};
    light_in.diffuse = {1.0F, 1.0F, 1.0F};
    light_in.light_diffuse = {1.0F, 1.0F, 1.0F};
    light_in.vertex_diffuse = {0.25F, 0.25F, 0.25F};
    light_in.vertex_specular = {0.5F, 0.5F, 0.5F};
    light_in.tangent_light = {0.0F, 0.0F, 1.0F};
    check(legacy::mesh_bump_light::reference_pixel(light_in)[0] == 2.0F * 1.25F * 1.0F + 0.5F,
        "MeshBumpLight reference pixel: 2 (n.L light + vertex) x base (1 + 5a) + normal alpha x vertex specular");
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
        "only the reflect pair reads the sky cube");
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
        check(legacy::upload_normal(true, authored, rotated) == authored
                  && legacy::upload_normal(false, authored, rotated) == rotated,
            "a bone-space-normal family uploads the authored normal, every other family the bind-space one");
    }
    {
        // 8308: the shield family carries the authored normal in its own vertex channel (skinning cannot rotate it).
        const auto channel = legacy::authored_normal_channel({0.0F, -2.0F, 0.0F});
        check(channel[0] == 0.0F && channel[1] == -1.0F && channel[2] == 0.0F,
            "the authored normal channel holds the unit authored normal");
        const auto none = legacy::authored_normal_channel({0.0F, 0.0F, 0.0F});
        check(none[0] == 0.0F && none[1] == 0.0F && none[2] == 0.0F, "a zero normal stays zero in the channel");
        check(legacy::carries_custom0(shield) && legacy::carries_custom0(false, true) && legacy::carries_custom0(true, false)
                  && !legacy::carries_custom0(false, false),
            "a bone-space-normal family uploads the CUSTOM0 channel");
        bool exclusive = true;
        for (const legacy::Family& family : legacy::families) exclusive = exclusive && !(family.authored_binormals && family.bone_space_normals);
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
    check(legacy::bone_space_normals(shield) && !legacy::bone_space_normals(selector(legacy::mesh_shield::farseer_family, RenderPass::transparent)),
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
    check(!rejection(planet).empty(), "Death Star requires all three auxiliary sampler bindings");
    planet.bindings = {{"NormalTexture", std::string("normal.tga")},
        {"CloudTexture", std::string("cloud.tga")}, {"CloudNormalTexture", std::string("cloud-normal.tga")}};
    check(rejection(planet).empty() && legacy::reads_effect_time(planet),
        "Death Star defaults to a scrolling cloud layer with distinct sampler bindings");
    planet.bindings.push_back({"CloudScrollRate", 0.0F});
    check(!legacy::reads_effect_time(planet), "zero cloud scroll requires no effect-clock writes");
    planet.bindings.back().value = std::string("invalid.tga");
    check(!rejection(planet).empty(), "cloud scroll is a finite scalar rather than a sampler");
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
    check(colorize.find("render_mode unshaded, fog_disabled, depth_draw_opaque, depth_test_default, cull_back;")
                != std::string_view::npos
            && colorize.find("pow(max(dot(normal_world, half_direction), 0.0), 16.0)") != std::string_view::npos
            && colorize.find("mix(base_linear_rgb, colorization * base_linear_rgb, base_sample.a)")
                != std::string_view::npos
            && colorize.find("2.0 * eawr_vertex_diffuse.rgb * surface + eawr_vertex_specular * gloss")
                != std::string_view::npos
            && colorize.find("uniform sampler2D GlossTexture") != std::string_view::npos,
        "MeshGlossColorize colorizes before MeshGloss lighting and gates specular by gloss red");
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
    for (const std::string_view unknown : {"alDefault.fx", "meshadditive.fx",
             "Planet.fx", "Nebula.fx", "TerrainMeshBump.fx", "TerrainMeshGloss.fx", "MeshShadowVolume.fx"}) {
        MaterialDescription material = selector(legacy::registry()[0], RenderPass::transparent);
        material.program = std::string(unknown);
        check(rejection(material) == "EAWR-RENDER-0001 unknown legacy material family '" + std::string(unknown)
                + "' has no implemented Godot adapter",
            std::string(unknown) + " stays an unknown legacy family");
    }
}


} // namespace legacy_family_test_support
