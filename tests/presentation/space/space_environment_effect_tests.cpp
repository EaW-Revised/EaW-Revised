#include "space_effect_support.hpp"

namespace eawr_space_test {

void test_environment_effect_routes() {
    using eawr::assets::MaterialParameter;
    using eawr::assets::ParameterKind;
    using eawr::assets::Vec4f;
    const auto binding_names = [](const space::EnvironmentEffectPlan& plan) {
        std::vector<std::string> names;
        for (const auto& binding : plan.material.bindings) names.push_back(binding.name);
        return names;
    };
    space::EnvironmentEffectInputs inputs;
    inputs.id = "synthetic-explicit-inputs";
    inputs.time_seconds = 0.25F;
    inputs.light_scale = {1, 1, 1, 1};
    inputs.light_direction = {1, 0, 0};
    inputs.ambient_light = {0.2F, 0.2F, 0.2F};
    inputs.diffuse_light = {0.8F, 0.8F, 0.8F};
    inputs.specular_light = {1, 1, 1};

    auto model = sky_model();
    auto& surface = model.meshes[0].submeshes[0];
    for (auto& vertex : surface.vertices) {
        vertex.normal = {1, 0, 0};
        vertex.color = {0.5F, 0.25F, 0.75F, 1};
    }
    surface.shader = "Planet.fx";
    surface.vertex_format = "alD3dVertNU2U3U3";
    surface.parameters.push_back({"CloudTexture", ParameterKind::texture, std::string("cloud.tga")});
    surface.parameters.push_back({"Emissive", ParameterKind::vector3, Vec3f{0.1F, 0.2F, 0.3F}});
    surface.parameters.push_back({"Diffuse", ParameterKind::vector3, Vec3f{0.6F, 0.7F, 0.8F}});
    surface.parameters.push_back({"Specular", ParameterKind::vector3, Vec3f{0.3F, 0.2F, 0.1F}});
    surface.parameters.push_back({"CloudScrollRate", ParameterKind::scalar, 0.4F});
    const auto planet = space::plan_environment_effect(model, 0, 0, "t0", inputs);
    expect(planet.status == space::EnvironmentEffectStatus::ready && planet.route_id == space::planet_route_id
               && planet.pass_name == "t0_p0" && planet.textures.size() == 2
               && planet.material.pass == eawr::presentation::RenderPass::opaque
               && planet.fields.size() == 6,
           "Planet t0 binds two textures and three authored colors under explicit lighting");
    for (const bool alpha : {false, true}) {
        const auto shader = space::environment_effect_shader(space::planet_route_id, alpha);
        for (const std::string_view name : {"BaseTexture", "CloudTexture"}) {
            expect(shader.find(std::string("uniform sampler2D ") + std::string(name)
                       + " : filter_linear_mipmap_anisotropic, repeat_enable;") != std::string::npos,
                   "Planet samplers use viewport-controlled anisotropy in both passes");
        }
    }
    expect(std::any_of(planet.fields.begin(), planet.fields.end(), [](const auto& field) {
        return field.name == "CloudScrollRate" && field.disposition == "consumed";
    }), "Planet t0 takes the authored cloud scroll rate");
    for (const float rate : {0.4F, -0.2F, 0.0F}) {
        surface.parameters.back().value = rate;
        const auto scrolling = space::plan_environment_effect(model, 0, 0, "galaxy_scroll", inputs);
        const auto binding = std::find_if(scrolling.material.bindings.begin(), scrolling.material.bindings.end(),
            [](const auto& value) { return value.name == "CloudScrollRate"; });
        expect(scrolling.status == space::EnvironmentEffectStatus::ready
                   && scrolling.route_id == space::galaxy_planet_route_id
                   && binding != scrolling.material.bindings.end() && std::get<float>(binding->value) == rate
                   && scrolling.material.program.find("eawr_effect_time * CloudScrollRate") != std::string::npos,
               "galaxy planet preserves each authored rate in the scrolling sampler");
    }
    surface.parameters.back().value = 0.4F;
    auto without_rate = model;
    without_rate.meshes[0].submeshes[0].parameters.pop_back();
    const auto default_rate = space::plan_environment_effect(without_rate, 0, 0, "galaxy_scroll", inputs);
    expect(default_rate.status == space::EnvironmentEffectStatus::ready
               && default_rate.material.program.find("uniform float CloudScrollRate;") != std::string::npos,
           "galaxy planet declares the rate when the material omits it");
    // GPR-01: both planet materials consume the atmosphere rim fields and draw the same rim.
    auto rimmed = model;
    rimmed.meshes[0].submeshes[0].parameters.push_back({"Atmosphere", ParameterKind::vector4, Vec4f{0.627F, 0.831F, 1.0F, 1.0F}});
    rimmed.meshes[0].submeshes[0].parameters.push_back({"AtmospherePower", ParameterKind::scalar, 3.0F});
    const auto rim_galaxy = space::plan_environment_effect(rimmed, 0, 0, "galaxy_scroll", inputs);
    const auto rim_plain = space::plan_environment_effect(rimmed, 0, 0, "t0", inputs);
    const auto bound = [](const space::EnvironmentEffectPlan& plan, const std::string_view name) {
        return std::any_of(plan.material.bindings.begin(), plan.material.bindings.end(),
            [&](const auto& value) { return value.name == name; });
    };
    const auto disposition = [](const space::EnvironmentEffectPlan& plan, const std::string_view name) {
        for (const auto& field : plan.fields) if (field.name == name) return field.disposition;
        return std::string("absent");
    };
    expect(rim_galaxy.status == space::EnvironmentEffectStatus::ready && bound(rim_galaxy, "Atmosphere")
               && bound(rim_galaxy, "AtmospherePower") && disposition(rim_galaxy, "Atmosphere") == "consumed"
               && disposition(rim_galaxy, "AtmospherePower") == "consumed"
               && rim_galaxy.material.program.find("uniform vec4 Atmosphere;") != std::string::npos
               && rim_galaxy.material.program.find("pow(max(1.0 - dot(world_normal, toward_eye), 1.0e-6), AtmospherePower)")
                      != std::string::npos
               && rim_galaxy.material.program.find("Atmosphere.rgb * eawr_atmosphere_rim") != std::string::npos,
           "galaxy planet binds the authored atmosphere colour and power and adds the rim before the lighting multiply");
    expect(rim_plain.status == space::EnvironmentEffectStatus::ready && bound(rim_plain, "Atmosphere")
               && bound(rim_plain, "AtmospherePower") && disposition(rim_plain, "Atmosphere") == "consumed"
               && disposition(rim_plain, "AtmospherePower") == "consumed"
               && rim_plain.material.program.find("pow(max(1.0 - dot(world_normal, toward_eye), 1.0e-6), AtmospherePower)")
                      != std::string::npos
               && rim_plain.material.program.find(
                      "2.0 * (base.rgb + Atmosphere.rgb * eawr_atmosphere_rim) * (eawr_fill + Diffuse * sun * facing)")
                      != std::string::npos
               && rim_plain.material.program.find("ALBEDO = mix(surface, cloud_layer, cloud.a) * eawr_unit_light_scale;")
                      != std::string::npos,
           "the plain planet route lights the rimmed surface and lays the cloud layer over it");
    // GPR-05: the battle planet takes the authored cloud rate and scrolls the cloud and cloud normal maps only.
    const auto& drift = rim_plain.material.program;
    expect(bound(rim_plain, "CloudScrollRate") && disposition(rim_plain, "CloudScrollRate") == "consumed"
               && drift.find("eawr_cloud_uv = UV + vec2(eawr_effect_time * CloudScrollRate, 0.0);") != std::string::npos
               && drift.find("texture(CloudTexture, eawr_cloud_uv)") != std::string::npos
               && drift.find("texture(CloudNormalTexture, eawr_cloud_uv)") != std::string::npos
               && drift.find("texture(BaseTexture, UV)") != std::string::npos
               && drift.find("texture(NormalTexture, UV)") != std::string::npos,
           "the plain planet scrolls its cloud layer on the effect clock and keeps the surface still");
    // GPR-03: city lights on the night side of the plain planet only, masked by the base alpha and twice by the cloud layer.
    auto city = rimmed;
    city.meshes[0].submeshes[0].parameters.push_back({"CityColor", ParameterKind::vector4, Vec4f{1.0F, 0.5F, 0.25F, 0.0F}});
    const auto city_plain = space::plan_environment_effect(city, 0, 0, "t0", inputs);
    const auto city_galaxy = space::plan_environment_effect(city, 0, 0, "galaxy_scroll", inputs);
    expect(city_plain.status == space::EnvironmentEffectStatus::ready && bound(city_plain, "CityColor")
               && disposition(city_plain, "CityColor") == "consumed"
               && city_plain.material.program.find("eawr_night = clamp(-32.0 * dot(world_normal, toward_light), 0.0, 1.0);")
                      != std::string::npos
               && city_plain.material.program.find(
                      "+ CityColor * (base.a * eawr_night * (1.0 - cloud.a))")
                      != std::string::npos,
           "the plain planet route adds unlit city lights on the night side");
    expect(city_galaxy.status == space::EnvironmentEffectStatus::ready && !bound(city_galaxy, "CityColor")
               && disposition(city_galaxy, "CityColor") == "recorded_not_consumed"
               && city_galaxy.material.program.find("CityColor") == std::string::npos,
           "the galaxy planet draws no city lights");
    // GPR-04: the plain planet lists its normal maps apart, as optional, and lights through them; the galaxy one does not.
    auto mapped = rimmed;
    mapped.meshes[0].submeshes[0].parameters.push_back({"NormalTexture", ParameterKind::texture, std::string("surface_n.tga")});
    mapped.meshes[0].submeshes[0].parameters.push_back({"CloudNormalTexture", ParameterKind::texture, std::string("cloud_n.tga")});
    const auto mapped_plain = space::plan_environment_effect(mapped, 0, 0, "t0", inputs);
    const auto mapped_galaxy = space::plan_environment_effect(mapped, 0, 0, "galaxy_scroll", inputs);
    expect(mapped_plain.status == space::EnvironmentEffectStatus::ready
               && mapped_plain.normal_maps == std::vector<std::pair<std::string, std::string>>{
                   {"NormalTexture", "surface_n.tga"}, {"CloudNormalTexture", "cloud_n.tga"}}
               && mapped_plain.textures.size() == 2 && !bound(mapped_plain, "NormalTexture")
               && disposition(mapped_plain, "NormalTexture") == "consumed"
               && mapped_plain.material.program.find("pow(clamp(dot(surface_normal, eawr_tangent_half), 0.0, 1.0), 16.0) * surface_map.a")
                      != std::string::npos
               && mapped_plain.material.program.find("vec3 cloud_layer = 2.0 * (cloud.rgb * sun * cloud_facing + eawr_fill);")
                      != std::string::npos,
           "the plain planet lists optional normal maps and lights through them");
    // The tangent frame is the authored one: binormal from CUSTOM0, light and half vector renormalised in that frame.
    const auto& lit = mapped_plain.material.program;
    expect(mapped_plain.material.authored_binormals && !mapped_galaxy.material.authored_binormals
               && lit.find("vec3 binormal_model = CUSTOM0.x * tangent_model + CUSTOM0.y * normal_model") != std::string::npos
               && lit.find("eawr_tangent_light = normalize(vec3(") != std::string::npos
               && lit.find("eawr_tangent_half = normalize(vec3(") != std::string::npos
               && lit.find("vec4(BINORMAL") == std::string::npos,
           "the plain planet lights in the authored tangent frame");
    expect(mapped_galaxy.status == space::EnvironmentEffectStatus::ready && mapped_galaxy.normal_maps.empty()
               && disposition(mapped_galaxy, "NormalTexture") == "recorded_not_consumed",
           "the galaxy planet takes no normal maps");
    auto mixed_planet = model;
    auto& mixed_planet_parameters = mixed_planet.meshes[0].submeshes[0].parameters;
    mixed_planet_parameters[0].name = "basetexture";
    mixed_planet_parameters[1].name = "cLoUdTeXtUrE";
    mixed_planet_parameters[2].name = "emissive";
    mixed_planet_parameters[3].name = "DIFFUSE";
    mixed_planet_parameters[4].name = "sPeCuLaR";
    mixed_planet_parameters[5].name = "cloudscrollrate";
    const auto canonical_planet = space::plan_environment_effect(mixed_planet, 0, 0, "t0", inputs);
    expect(canonical_planet.status == space::EnvironmentEffectStatus::ready
               && canonical_planet.textures == std::vector<std::pair<std::string, std::string>>{
                   {"BaseTexture", "eawr_space_a.tga"}, {"CloudTexture", "cloud.tga"}}
               && binding_names(canonical_planet) == std::vector<std::string>{
                   "BaseTexture", "CloudTexture", "Emissive", "Diffuse", "Specular", "CloudScrollRate",
                   "eawr_effect_time", "eawr_effect_light_scale", "eawr_effect_light_direction",
                   "eawr_effect_ambient", "eawr_effect_diffuse", "eawr_effect_specular"}
               && canonical_planet.fields[5].name == "CloudScrollRate",
           "Planet mixed-case fields bind the canonical shader uniform names");
    expect(space::plan_environment_effect(model, 0, 0, "sph_t2", inputs).status
               == space::EnvironmentEffectStatus::technique_unsupported,
           "Planet programmable technique stays closed");
    inputs.light_direction = {0, 0, 0};
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::input_invalid,
           "Planet rejects a zero light direction");
    inputs.light_direction = {1, 0, 0};
    inputs.light_scale.w = 0.5F;
    const auto blended = space::plan_environment_effect(model, 0, 0, "t0", inputs);
    expect(blended.status == space::EnvironmentEffectStatus::ready
               && blended.material.pass == eawr::presentation::RenderPass::transparent
               && blended.material.program.find("ALPHA =") != std::string::npos,
           "Planet alpha branch selects explicit SRCALPHA blend path");
    inputs.light_scale.w = 1;
    surface.parameters.push_back({"CloudTexture", ParameterKind::texture, std::string("duplicate.tga")});
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::field_invalid, "duplicate Planet texture blocks");
    surface.parameters.pop_back();
    surface.parameters.erase(surface.parameters.begin() + 1);
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::field_missing, "missing Planet cloud texture blocks");

    surface.shader = "Nebula.fx";
    surface.vertex_format = "alD3dVertNU2C";
    surface.parameters.clear();
    surface.parameters.push_back({"BaseTexture", ParameterKind::texture, std::string("nebula.tga")});
    surface.parameters.push_back({"UVScrollRate", ParameterKind::vector4, Vec4f{0.25F, -0.5F, 0, 0}});
    surface.parameters.push_back({"DistortionScale", ParameterKind::scalar, 2.0F});
    surface.parameters.push_back({"SFreq", ParameterKind::scalar, 0.1F});
    surface.parameters.push_back({"TFreq", ParameterKind::scalar, 0.2F});
    const auto nebula = space::plan_environment_effect(model, 0, 0, "t0", inputs);
    expect(nebula.status == space::EnvironmentEffectStatus::ready && nebula.route_id == space::nebula_route_id
               && nebula.textures.size() == 1
               && nebula.material.pass == eawr::presentation::RenderPass::transparent
               && nebula.material.program.find("blend_add") != std::string::npos,
           "Nebula t0 binds authored scroll, distortion, and additive state");
    auto mixed_nebula = model;
    auto& mixed_nebula_parameters = mixed_nebula.meshes[0].submeshes[0].parameters;
    mixed_nebula_parameters[0].name = "basetexture";
    mixed_nebula_parameters[1].name = "uvscrollrate";
    mixed_nebula_parameters[2].name = "DISTORTIONSCALE";
    mixed_nebula_parameters[3].name = "sfreq";
    mixed_nebula_parameters[4].name = "tFrEq";
    const auto canonical_nebula = space::plan_environment_effect(mixed_nebula, 0, 0, "t0", inputs);
    expect(canonical_nebula.status == space::EnvironmentEffectStatus::ready
               && canonical_nebula.textures == std::vector<std::pair<std::string, std::string>>{
                   {"BaseTexture", "nebula.tga"}}
               && binding_names(canonical_nebula) == std::vector<std::string>{
                   "BaseTexture", "UVScrollRate", "DistortionScale", "SFreq", "TFreq",
                   "eawr_effect_time", "eawr_effect_light_scale"},
           "Nebula mixed-case fields bind the canonical shader uniform names");
    surface.parameters[2].value = std::numeric_limits<float>::infinity();
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::field_nonfinite, "nonfinite Nebula distortion blocks");
    surface.parameters[2].value = 2.0F;
    surface.parameters.push_back({"OtherTexture", ParameterKind::texture, std::string("other.tga")});
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::field_invalid, "unreviewed Nebula texture blocks");
    surface.parameters.pop_back();
    surface.vertex_format = "alD3dVertNU2";
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::geometry_invalid, "Nebula requires NU2C vertex colour");
    surface.vertex_format = "alD3dVertNU2C";
    model.bones[0].billboard = 7;
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::hierarchy_unsupported, "placed Nebula billboard stays closed");
    model.bones[0].billboard = 0;
    surface.shader = "Nebula.fxo";
    const auto compiled_nebula = space::plan_environment_effect(model, 0, 0, "t0", inputs);
    expect(compiled_nebula.status == nebula.status && compiled_nebula.route_id == nebula.route_id,
           "the compiled Nebula name plans like Nebula.fx (CEM-05)");
    surface.shader = "Nebula.fxx";
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::shader_unsupported, "another Nebula suffix stays closed");
    surface.shader = "Nebula.fx";
    inputs.id.clear();
    expect(space::plan_environment_effect(model, 0, 0, "t0", inputs).status
               == space::EnvironmentEffectStatus::input_invalid, "unnamed external clock and light state blocks");
}


void test_environment_effect_clock() {
    // #185: retail's scene clock gains LogicalFPS / 1000 = 0.03 s per 30 Hz
    // sim frame and wraps at 28800 s; one presentation tick stands for one.
    expect(space::environment_effect_time(0) == 0.0F, "the effect clock starts at zero");
    expect(near(space::environment_effect_time(1), 0.03F), "one tick is 0.03 s of effect time");
    expect(near(space::environment_effect_time(30), 0.9F), "a second of 30 Hz ticks is 0.9 s of effect time");
    expect(near(space::environment_effect_time(59), 1.77F), "the default held capture tick");
    expect(near(space::environment_effect_time(space::effect_clock_wrap_ticks - 1), 28799.97F, 1.0e-2F),
           "the clock runs up to its wrap");
    expect(space::environment_effect_time(space::effect_clock_wrap_ticks) == 0.0F, "the clock wraps at 28800 s");
    expect(space::environment_effect_time(space::effect_clock_wrap_ticks + 30)
               == space::environment_effect_time(30), "a wrapped clock repeats");
    expect(near(static_cast<float>(space::effect_clock_wrap_ticks * space::effect_clock_seconds_per_tick),
                28800.0F), "the wrap is 28800 s");
}


} // namespace eawr_space_test
