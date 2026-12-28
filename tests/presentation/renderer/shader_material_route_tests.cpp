#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include "../../support/check.hpp"
#include <bit>
#include <cmath>
#include <iostream>
#include <cstdlib>
#include <new>
#include <limits>
#include <sstream>

namespace {
std::size_t hot_allocations{};
bool track_hot_allocations{};
}
void* operator new(std::size_t bytes) {
    if (track_hot_allocations) ++hot_allocations;
    if (void* memory = std::malloc(bytes ? bytes : 1U)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using namespace eawr;
namespace material = presentation::shader_material;
namespace route = material::routing;
namespace activation = presentation::shader_activation;
namespace evaluation = presentation::shader_evaluation;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }
// colour: the one numeric parameter is the engine-fed team colour (named Colorization), read through a per-instance uniform.
// columns: the declared width of the one numeric parameter (float4 unless a test declares a narrower vector or a scalar).
std::shared_ptr<activation::Generation> generation(bool time = false, bool texture = false, bool colour = false, std::uint32_t columns = 4U) {
    auto resident = std::make_shared<material::Resident>();
    auto& program = resident->program;
    program.material.route = presentation::MaterialRoute::modern_spatial;
    if (colour) program.instance_defaults.push_back({"numeric", assets::Vec4f{}});
    else program.material.bindings.push_back({"numeric", assets::Vec4f{}});
    const presentation::shader_bindings::NumericShape shape{assets::EffectValueKind::floating,
        time || columns == 1U ? assets::EffectValueCategory::scalar : assets::EffectValueCategory::vector, 1U, time ? 1U : columns, 1U};
    const std::string parameter_name = colour ? "Colorization" : "Tint";
    if (!time) program.parameters.push_back({3U, parameter_name, shape});
    if (colour) program.colorization = 3U;
    evaluation::Uniform uniform;
    uniform.binding.name = time ? "Clock" : parameter_name;
    uniform.binding.shape = shape;
    uniform.binding.register_set = assets::EffectRegisterSet::floating4;
    uniform.binding.register_count = 1U;
    uniform.binding.source = presentation::shader_bindings::ConstantSource::effect_parameter;
    uniform.binding.parameter = 3U;
    uniform.operand.kind = assets::EffectValueKind::floating;
    uniform.operand.parameters.push_back({3U, {}});
    if (time) {
        uniform.binding.engine_input = presentation::shader_bindings::EngineInput::time;
        uniform.operand.parameters[0U].engine_input = uniform.binding.engine_input;
    } else uniform.operand.defaults.assign(columns, std::bit_cast<std::uint32_t>(1.0F));
    uniform.words = 4U;
    program.vertex.updates.words = 4U;
    program.vertex.updates.uniforms.push_back(std::move(uniform));
    program.vertex.uniforms.push_back({"numeric", {presentation::shader_lowering::Scalar::floating, 4U}, 0U, 0U, colour});
    if (texture) {
        program.textures.push_back({"sampled", "Image", "authored", {}});
        program.material.bindings.push_back({"sampled", std::string("authored")});
    }
    auto result = std::make_shared<activation::Generation>(); result->id = 1U;
    activation::EffectResult effect; effect.input.effect = "data/art/shaders/engine/invented";
    effect.variants.push_back({{}, presentation::shader_report::Route::translated, std::move(resident), {}});
    result->effects.push_back(std::move(effect)); return result;
}
void controls() {
    check(route::recognized_pci_vendor("NVIDIA Corporation") == 0x10deU
        && route::recognized_pci_vendor("AMD") == 0x1002U
        && route::recognized_pci_vendor("Intel") == 0x8086U,
        "recognized actual driver names preserve vendor-filter PCI identity");
    check(!route::recognized_pci_vendor("Unknown") && !route::recognized_pci_vendor("Mesa/X.org")
        && !route::recognized_pci_vendor("nvidia") && !route::recognized_pci_vendor(""),
        "unknown or guessed vendor strings cannot become vendor zero or bypass a filter");
    material::Program provider_policy;
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none
        && route::provider_refusal(provider_policy, true) == route::ProviderRefusal::fog_variant,
        "with fog of war a program without our fog of war stage is refused (SAC-28)");
    provider_policy.fog_of_war = material::Program::FogOfWar::sampled;
    check(route::provider_refusal(provider_policy, true) == route::ProviderRefusal::none,
        "a program that consumes the live grid directly qualifies with fog enabled");
    provider_policy.fog_of_war = material::Program::FogOfWar::stage;
    check(route::provider_refusal(provider_policy, true) == route::ProviderRefusal::none,
        "with fog of war a program with our fog of war stage is drawn (SAC-28)");
    check(route::provider_refusal(provider_policy, false, true) == route::ProviderRefusal::skinning,
        "a mesh with moving bones is refused by an effect that does not pose its vertices");
    provider_policy.posed_bones = true;
    check(route::provider_refusal(provider_policy, false, true) == route::ProviderRefusal::none
        && route::provider_refusal(provider_policy, true, true) == route::ProviderRefusal::none,
        "a skinned effect rewritten for posed vertices draws a mesh with moving bones, with fog of war too (SAC-27, SAC-28)");
    provider_policy.posed_bones = false;
    const auto colour_shape = [](std::uint32_t columns, assets::EffectValueKind kind = assets::EffectValueKind::floating) {
        return presentation::shader_bindings::NumericShape{kind, assets::EffectValueCategory::vector, 1U, columns, 1U};
    };
    provider_policy.parameters.push_back({0U, "Colorization", colour_shape(4U)});
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none,
        "a float4 Colorization parameter takes the per-entity team colour and no longer refuses");
    provider_policy.parameters[0U].shape = colour_shape(3U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none,
        "a float3 Colorization parameter takes the per-entity team colour");
    provider_policy.parameters[0U].shape = colour_shape(2U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::colorization,
        "a Colorization parameter the team colour cannot fill (float2) selects the explicit fallback");
    provider_policy.parameters[0U].shape = colour_shape(4U, assets::EffectValueKind::integer);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::colorization,
        "an integer Colorization parameter is not a colour and refuses");
    provider_policy.parameters.clear();
    provider_policy.changing_state = true;
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::changing_state,
        "a render state that can change after the upload refuses");
    provider_policy.changing_state = false;
    {
        // SAC-15: an effect that is refused after the activation is named once, whoever finds it and however many surfaces it has.
        const activation::Generation published;
        const auto shared = published; // two renderers of one generation
        const core::Diagnostic missing{.code = "TEST", .message = "no texture", .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
        const auto line = route::late_refusal(published, "Invented.fx", missing);
        check(line.starts_with("Invented.fx: a surface is not translated (no texture)"), "the first refusal names the effect and the reason");
        check(route::late_refusal(shared, "INVENTED.FX", missing).empty(), "the next surface of the effect gives no second line");
        check(!route::late_refusal(shared, "Other.fx", missing).empty() && published.late_refusals->size() == 2U,
            "every refused effect is counted once");
    }
    using material::vertex_semantic_bit;
    provider_policy.vertex_semantics = material::carried_vertex_semantics;
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none,
        "position, first UV set, normal, tangent and binormal reads are carried by the shared upload");
    provider_policy.vertex_semantics = vertex_semantic_bit(material::usage_binormal, 0U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none,
        "the authored binormal rides in CUSTOM0 and no longer refuses");
    provider_policy.vertex_semantics |= vertex_semantic_bit(material::usage_color, 0U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::none,
        "colour 0 rides the packed colour channel the original also packs, and no longer refuses");
    provider_policy.vertex_semantics = vertex_semantic_bit(material::usage_color, 1U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::vertex_attributes,
        "a second colour set is not carried and still refuses");
    provider_policy.vertex_semantics = vertex_semantic_bit(material::usage_texcoord, 1U);
    check(route::provider_refusal(provider_policy, false) == route::ProviderRefusal::vertex_attributes,
        "the second UV set is not carried and still refuses");
    check(material::vertex_semantic_names(material::carried_vertex_semantics)
        == "POSITION0 NORMAL0 TEXCOORD0 TANGENT0 BINORMAL0 COLOR0", "semantic names list usage order then index");
    std::ostringstream report;
    report << "{\n  \"scene\":{},\n";
    const auto before = report.str();
    route::write_route_report(report, false, 9U, 8U, 7U, 6U);
    check(report.str() == before, "activation OFF report hook appends zero bytes even with retained prior counters");
    route::write_route_report(report, true, 9U, 8U, 7U, 6U, 5U, 4U, 3U, 2U);
    check(report.str() == before + "  \"shader_translation\":{\"selection_policy\":\"desktop-ST-O1\",\"uploaded\":9,\"approximated\":8,\"refused\":7,\"missing_green\":6,\"late_compiles\":5,\"late_refusals\":4,\"second_materials\":3,\"second_meshes\":2},\n",
        "enabled report distinguishes actual native, adapter approximation, refusal and missing-green counts");
    const auto enabled = report.str();
    route::write_route_report(report, false, 9U, 8U, 7U, 6U);
    check(report.str() == enabled, "switching report activation OFF preserves existing bytes");
    std::cout << "shader route inline bytes: surface=" << sizeof(route::Surface)
        << " override=" << sizeof(route::NumericOverride)
        << " input=" << sizeof(evaluation::ParameterInput)
        << " texture-request=" << sizeof(route::TextureRequest)
        << " generation-pin=" << sizeof(std::shared_ptr<const activation::Generation>) << '\n';
    presentation::FixedCamera camera;
    camera.width = 1600U; camera.height = 800U;
    camera.near_plane = 2.0F; camera.far_plane = 10.0F; camera.vertical_fov_degrees = 90.0F;
    const auto projection = route::source_projection(camera);
    check(bool(projection), "finite current camera supplies the source projection");
    if (projection) {
        const auto close = [](float left, float right) { return std::abs(left - right) < 0.00001F; };
        const auto depth = [&](float distance) { return ((*projection)[10U] * -distance + (*projection)[14U]) / ((*projection)[11U] * -distance); };
        check(close(depth(2.0F), 0.0F) && close(depth(10.0F), 1.0F) && close(depth(4.0F), 0.625F)
            && close((*projection)[0U], 0.5F) && close((*projection)[5U], 1.0F),
            "source projection retains D3D near/middle/far depth and vertical-FOV aspect");
        route::Matrix world{};
        world[0U] = world[5U] = world[10U] = world[15U] = 1.0F; world[14U] = -4.0F;
        const auto combined = route::multiply(*projection, world);
        check(close(combined[14U], 2.5F) && close(combined[15U], 4.0F),
            "column-major projection times world preserves the source row-vector transpose convention");
    }
    camera.near_plane = 0.0F;
    check(!route::source_projection(camera), "invalid near plane cannot supply a guessed projection");
    camera.near_plane = 2.0F; camera.far_plane = std::numeric_limits<float>::infinity();
    check(!route::source_projection(camera), "nonfinite camera projection refuses its provider");
    std::size_t resolutions{};
    const auto resolve = [&](std::string_view declared) -> std::optional<std::string> {
        ++resolutions;
        if (route::unset_texel_value(declared)) return std::string(declared);
        if (declared == "authored" || declared == "replacement") return "data/art/textures/" + std::string(declared) + ".dds";
        return {};
    };
    auto off = route::bind({}, "invalid:/shader", {}, {}, resolve);
    check(off && !off.value() && resolutions == 0U, "default-off route performs no identity, resource or compiler work");
    const auto identity = route::effect_identity("Engine\\Invented.FXO");
    check(identity && identity.value() == "data/art/shaders/engine/invented", "route identity preserves canonical shader subdirectories");
    auto owner = generation(false, true);
    {
        check(route::grass_wind({}) == std::array<float, 4U>{}
            && route::grass_wind({3.0F, 0.0F, 4.0F}) == std::array{0.6F, -0.8F, 0.0F, 5.0F}
            && route::grass_wind({0.0F, 0.0F, -4.0F}) == std::array{0.0F, 1.0F, 0.0F, 4.0F},
            "grass takes source-axis direction and speed, including a 90 degree heading and calm (W-06)");
        auto scene = generation(false, true);
        auto& program = const_cast<material::Resident&>(
            dynamic_cast<const material::Resident&>(*scene->effects[0U].variants[0U].artifact)).program;
        using Input = presentation::shader_bindings::EngineInput;
        program.textures.front().engine = Input::cloud_texture;
        program.textures.push_back({"grid", {}, {}, Input::fog_texture});
        program.fog_of_war = material::Program::FogOfWar::sampled;
        auto drawn = route::bind(scene, "Engine/Invented.fx", {}, {}, resolve, [](Input input) {
            return input == Input::cloud_texture ? std::optional{std::string(route::cloud_layer)} : std::nullopt;
        });
        check(drawn && drawn.value() && drawn.value()->textures.empty() && resolutions == 0U
            && std::get<std::string>(drawn.value()->instance.material.bindings.back().value) == route::cloud_layer,
            "map clouds share their scene texture and the live grid never enters the image resolver");
        check(!route::bind(scene, "Engine/Invented.fx", {}, {}, resolve), "an absent cloud provider still refuses");
    }
    auto late = route::bind(owner, "late.fx", {}, {}, resolve);
    check(late && !late.value() && resolutions == 0U, "unknown battle-time effects keep the existing fallback without work");
    {
        // CEV-11: a file in the terrain folder keeps its folder, and a surface names it without.
        auto ground = generation(false, true);
        ground->effects[0U].input.effect = "data/art/shaders/terrain/invented";
        const auto drawn = route::bind(ground, "Invented.fx", {}, {}, resolve);
        check(drawn && drawn.value(), "a surface finds the effect that is mounted in the terrain folder");
        const auto elsewhere = route::bind(ground, "Engine/Invented.fx", {}, {}, resolve);
        check(elsewhere && !elsewhere.value(), "a name with another folder means that folder");
    }
    {
        // Two admitted variants: the higher one samples an image that does not resolve, the lower one an image that does.
        auto two = generation(false, true);
        auto& higher = const_cast<material::Resident&>(
            dynamic_cast<const material::Resident&>(*two->effects[0U].variants[0U].artifact));
        higher.program.textures[0U] = {"sampled", "Missing", "absent", {}};
        check(!route::bind(two, "Engine/Invented.fx", {}, {}, resolve), "a lone variant whose image does not resolve refuses");
        const auto lower_owner = generation(false, true);
        two->effects[0U].variants.push_back(lower_owner->effects[0U].variants[0U]);
        const auto* lower = material::find(*two, "data/art/shaders/engine/invented", 1U);
        check(lower && !material::find(*two, "data/art/shaders/engine/invented", 2U), "variants are walked in order and end");
        auto fallen = route::bind(two, "Engine/Invented.fx", {}, {}, resolve);
        check(fallen && fallen.value() && lower && fallen.value()->program == &lower->program,
            "a higher variant that cannot bind gives the surface the next one");
        std::size_t offered{};
        auto qualified = route::bind(two, "Engine/Invented.fx", {}, {}, resolve, {}, {},
            [&](const material::Program&) -> std::optional<core::Diagnostic> {
                if (++offered < 2U) return core::Diagnostic{.code = "TEST-HIGH", .message = "refused", .logical_path = {},
                    .line = {}, .column = {}, .source_id = {}};
                return {};
            });
        check(offered == 2U && qualified && qualified.value(), "a variant the caller refuses is passed over");
        const auto* first = material::find(*two, "data/art/shaders/engine/invented", 0U);
        higher.program.textures[0U] = lower->program.textures[0U];
        std::size_t seen{};
        const auto accepted = route::bind(two, "Engine/Invented.fx", {}, {}, resolve, {}, {}, {},
            [&](const route::Surface& surface) -> std::optional<core::Diagnostic> {
                ++seen;
                if (surface.instance.valid && surface.program == &first->program) return core::Diagnostic{.code = "TEST-BOUND",
                    .message = "refused", .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
                return {};
            });
        check(seen == 2U && accepted && accepted.value() && accepted.value()->program == &lower->program,
            "a variant can also be refused by the values it was bound with");
        higher.program.textures[0U] = {"sampled", "Missing", "absent", {}};
        std::size_t refusals{};
        const auto none = route::bind(two, "Engine/Invented.fx", {}, {}, resolve, {}, {},
            [&](const material::Program&) -> std::optional<core::Diagnostic> {
                return core::Diagnostic{.code = ++refusals == 1U ? "TEST-HIGHEST" : "TEST-LOWER", .message = "refused",
                    .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
            });
        check(refusals == 2U && !none && none.error().code == "TEST-HIGHEST",
            "when every variant is refused the highest variant's refusal is the one reported");
    }
    {
        // SAC-37: the load admitted the second and the third technique (the first was refused). What draws is each surface's own answer.
        auto three = generation(false, true);
        auto& effect = three->effects[0U];
        const activation::Diagnostic passes{presentation::shader_report::FailureStage::technique_admission,
            presentation::shader_report::Reason::unsupported_technique};
        effect.techniques = {{0U, "first", passes, "two draw passes"}, {1U, "second"}, {2U, "thi\nrd"}};
        effect.variants.push_back(generation(false, true)->effects[0U].variants[0U]);
        for (const std::uint64_t index : {1U, 2U}) {
            auto& variant = effect.variants[index - 1U]; variant.variant.technique = index;
            const_cast<material::Resident&>(dynamic_cast<const material::Resident&>(*variant.artifact)).technique = index;
        }
        const auto image = [&](const std::size_t at, const material::Texture& recipe) {
            const_cast<material::Resident&>(dynamic_cast<const material::Resident&>(*effect.variants[at].artifact)).program.textures[0U] = recipe;
        };
        const auto notes = activation::technique_notes(*three);
        check(notes.size() == 1U && notes[0U] == "data/art/shaders/engine/invented: the best technique that passed is second; "
            "refused above it: first (unsupported_technique: two draw passes)", "the load's line speaks of what passed, not of what is drawn");
        const auto best = route::bind(three, "Engine/Invented.fx", {}, {}, resolve);
        check(best && best.value() && best.value()->technique == 1U && !best.value()->passed_over
            && route::lower_technique(*three, "Engine/Invented.fx", *best.value()).empty(), "a surface of the best admitted technique has no line");
        image(0U, {"sampled", "Missing", "absent", {}});
        {
            // A backdrop planet: the question asked for the world binds the third technique, and the upload as a planet refuses it,
            // because it blends and writes depth. So only what the upload took may be named as drawn.
            auto& third = const_cast<material::Resident&>(dynamic_cast<const material::Resident&>(*effect.variants[1U].artifact)).program;
            const auto pass = third.material.pass; const bool depth = third.writes_depth;
            third.material.pass = presentation::RenderPass::transparent; third.writes_depth = true;
            const auto question = route::bind(three, "Engine/Invented.fx", {}, {}, resolve);
            check(question && question.value() && question.value()->technique == 2U, "as an object of the world the planet would take the third technique");
            const auto planet = route::bind(three, "Engine/Invented.fx", {}, {}, resolve, {}, {}, {},
                [](const route::Surface& surface) -> std::optional<core::Diagnostic> {
                    if (!material::blends_with_depth(*surface.program, surface.instance)) return {};
                    return core::Diagnostic{.code = "TEST-PLANET", .message = "blended with depth", .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
                });
            check(!planet && three->lower_techniques->empty(), "the planet's upload refuses it, and no line has said that it is drawn");
            third.material.pass = pass; third.writes_depth = depth;
        }
        const auto lower = route::bind(three, "Engine/Invented.fx", {}, {}, resolve);
        check(lower && lower.value() && lower.value()->technique == 2U && lower.value()->passed_over, "a missing image sends the surface to the third technique");
        if (lower && lower.value()) {
            check(route::lower_technique(*three, "Engine/Invented.fx", *lower.value())
                == "Engine/Invented.fx: a surface is drawn with the technique thi\\x0ard, not with second (surface texture resource is unavailable)",
                "the technique that is really drawn is named, with the reason");
            check(route::lower_technique(*three, "ENGINE/INVENTED.FX", *lower.value()).empty() && three->lower_techniques->size() == 1U
                && three->late_refusals->empty(), "once per effect and technique, and it is no refusal");
        }
        image(1U, {"sampled", "Missing", "absent", {}});
        const auto refused = route::bind(three, "Engine/Invented.fx", {}, {}, resolve);
        check(!refused && !route::late_refusal(*three, "Engine/Invented.fx", refused.error()).empty() && three->late_refusals->size() == 1U,
            "a surface none of them suits is named as not translated");
    }
    const std::array parameters{assets::MaterialParameter{"Tint", assets::ParameterKind::vector4, assets::Vec4f{2, 3, 4, 5}},
        assets::MaterialParameter{"Image", assets::ParameterKind::texture, std::string("replacement")}};
    auto bound = route::bind(owner, "Engine/Invented.fx", parameters, {}, resolve);
    const std::array runtime_override{presentation::MaterialBinding{"Tint", assets::Vec4f{11, 12, 13, 14}}};
    auto overridden = route::bind(owner, "Engine/Invented.fx", parameters, {}, resolve, {}, runtime_override);
    check(overridden && overridden.value(), "typed current material override admits without changing source parameters");
    if (overridden && overridden.value()) {
        const auto* value = std::get_if<assets::Vec4f>(&overridden.value()->instance.material.bindings[0U].value);
        check(value && value->x == 11.0F && value->w == 14.0F,
            "current team/material parameter override reaches the actual emitted source register");
    }
    const std::array repeated_override{runtime_override[0U], runtime_override[0U]};
    check(!route::bind(owner, "Engine/Invented.fx", parameters, {}, resolve, {}, repeated_override),
        "duplicate current material overrides cannot choose an incidental winner");
    check(bound && bound.value(), "admitted program binds authored numeric and texture overrides");
    if (bound && bound.value()) {
        const auto* tint = std::get_if<assets::Vec4f>(&bound.value()->instance.material.bindings[0U].value);
        check(tint && tint->x == 2.0F && tint->w == 5.0F && bound.value()->textures[0U].resource.ends_with("replacement.dds"),
            "numeric values and the actual texture parameter reach the translated material");
        const auto* words = bound.value()->instance.vertex.words.data();
        route::Surface moved(std::move(*bound.value()));
        check(bool(moved.update({})) && moved.instance.vertex.words.data() == words,
            "moving and updating a prepared surface preserves owned input/output buffers");
    }
    // S-35: an authored value is copied raw at its authored size; wider than declared keeps the first declared words, narrower is
    // rejected (the declared default stays) and is not a surface refusal.
    {
        const auto bound_vec4 = [&](const std::shared_ptr<activation::Generation>& generation_owner, assets::MaterialParameter value)
            -> const assets::Vec4f* {
            static std::unique_ptr<route::Surface> keep;
            const std::array values{std::move(value)};
            auto result = route::bind(generation_owner, "Engine/Invented.fx", values, {}, resolve);
            if (!result || !result.value()) return nullptr;
            keep = std::move(result).value();
            return std::get_if<assets::Vec4f>(&keep->instance.material.bindings[0U].value);
        };
        const auto narrow = generation(false, false, false, 3U);
        const auto* wider = bound_vec4(narrow, {"Tint", assets::ParameterKind::vector4, assets::Vec4f{2, 3, 4, 5}});
        check(wider && wider->x == 2.0F && wider->y == 3.0F && wider->z == 4.0F,
            "an authored vector4 for a declared float3 binds with its first three values");
        const auto* equal = bound_vec4(narrow, {"Tint", assets::ParameterKind::vector3, assets::Vec3f{6, 7, 8}});
        check(equal && equal->x == 6.0F && equal->y == 7.0F && equal->z == 8.0F, "an authored vector3 for a declared float3 binds exactly");
        const auto* kept = bound_vec4(owner, {"Tint", assets::ParameterKind::vector3, assets::Vec3f{1, 2, 3}});
        check(kept && kept->x == 1.0F && kept->y == 1.0F && kept->z == 1.0F && kept->w == 1.0F,
            "an authored vector3 for a declared float4 is rejected: the surface binds with the declared default");
        const auto* scalar_kept = bound_vec4(owner, {"Tint", assets::ParameterKind::scalar, 9.0F});
        check(scalar_kept && scalar_kept->x == 1.0F, "an authored scalar for a declared float4 keeps the declared default");
        const auto* int_kept = bound_vec4(owner, {"Tint", assets::ParameterKind::integer, std::int32_t{9}});
        check(int_kept && int_kept->x == 1.0F, "an authored integer for a declared float4 keeps the declared default (too narrow)");
        const auto scalar = generation(false, false, false, 1U);
        const auto* from_vec = bound_vec4(scalar, {"Tint", assets::ParameterKind::vector4, assets::Vec4f{2, 3, 4, 5}});
        check(from_vec && from_vec->x == 2.0F, "an authored vector4 for a declared float keeps its first value");
        const auto* from_int = bound_vec4(scalar, {"Tint", assets::ParameterKind::integer, std::int32_t{9}});
        check(from_int && std::bit_cast<std::uint32_t>(from_int->x) == 9U,
            "an authored integer for a declared float is the same four bytes, reinterpreted, not converted");
        check(!bound_vec4(scalar, {"Tint", assets::ParameterKind::scalar, std::nanf("")}),
            "a non-finite authored float still refuses the surface");
        check(!bound_vec4(owner, {"Tint", assets::ParameterKind::texture, std::string("text")}),
            "an authored text value for a numeric parameter still refuses the surface");
    }
    const std::array duplicates{parameters[0U], parameters[0U]};
    check(!route::bind(owner, "Engine/Invented.fx", duplicates, {}, resolve), "duplicate used parameters cannot choose an incidental winner");
    const std::array absent{assets::MaterialParameter{"Image", assets::ParameterKind::texture, std::string("absent")}};
    check(!route::bind(owner, "Engine/Invented.fx", absent, {}, resolve), "missing authored resources cannot acquire a visible replacement");
    {
        // UMT-01..03: a parameter the material never mentions reads the fixed texel of the sampling stage's shader model.
        const auto unset = [&](const std::uint32_t pixel_major, std::span<const assets::MaterialParameter> authored = {}) {
            auto unset_owner = generation(false, true);
            auto& program = const_cast<material::Resident&>(
                dynamic_cast<const material::Resident&>(*unset_owner->effects[0U].variants[0U].artifact)).program;
            program.textures[0U] = {"sampled", "Image", "", {}, material::unset_texel(pixel_major)};
            auto surface = route::bind(unset_owner, "Engine/Invented.fx", authored, {}, resolve);
            return surface && surface.value() ? surface.value()->textures[0U].resource : std::string{};
        };
        check(unset(1U) == route::unset_white && unset(2U) == route::unset_black_opaque,
            "an unset texture is white for a 1.x pixel stage and opaque black for a 2.0 one");
        check(unset(3U).empty(), "shader model 3 was not measured and still refuses an unset texture");
        check(unset(1U, absent).empty(), "a texture the material names but that is missing is not an unset one");
        const std::array set{assets::MaterialParameter{"Image", assets::ParameterKind::texture, std::string("authored")}};
        check(unset(1U, set).ends_with("authored.dds"), "an authored texture is used as it is");
        const auto white = route::unset_texel_value(route::unset_white), black = route::unset_texel_value(route::unset_black_opaque);
        check(white && (*white)[0U] == 255U && (*white)[3U] == 255U && black && (*black)[0U] == 0U && (*black)[3U] == 255U
            && !route::unset_texel_value("data/art/textures/white.dds"), "only the reserved names carry a fixed texel");
    }
    auto clock_owner = generation(true);
    const auto before_missing_provider = resolutions;
    check(!route::bind(generation(true, true), "Engine/Invented.fx", {}, {}, resolve)
        && resolutions == before_missing_provider,
        "missing numeric providers refuse before effect texture decoding");
    check(!route::bind(clock_owner, "Engine/Invented.fx", {}, {}, resolve), "current engine inputs are mandatory at surface preparation");
    const std::array stale_clock{assets::MaterialParameter{"Clock", assets::ParameterKind::scalar, 6.0F}};
    check(!route::bind(clock_owner, "Engine/Invented.fx", stale_clock, {}, resolve),
        "an authored field cannot substitute for a missing engine-owned clock provider");
    const std::array runtime_clock{presentation::MaterialBinding{"Clock", 6.0F}};
    check(!route::bind(clock_owner, "Engine/Invented.fx", {}, {}, resolve, {}, runtime_clock),
        "a current material override cannot substitute for an engine-owned clock provider");
    std::array clock_words{std::bit_cast<std::uint32_t>(7.0F)};
    const std::array clock_inputs{evaluation::EngineInput{presentation::shader_bindings::EngineInput::time,
        {assets::EffectValueKind::floating, clock_words}}};
    auto clock = route::bind(clock_owner, "Engine/Invented.fx", {}, clock_inputs, resolve);
    check(clock && clock.value(), "current scene provider admits the prepared surface");
    if (clock && clock.value()) {
        clock_words[0U] = std::bit_cast<std::uint32_t>(9.0F);
        check(bool(clock.value()->update(clock_inputs)), "live provider updates remain outside the compiler route");
        const auto* value = std::get_if<assets::Vec4f>(&clock.value()->instance.material.bindings[0U].value);
        check(value && value->x == 9.0F, "updated current input reaches its exact register");
        bool all_valid = true;
        const auto before_allocations = hot_allocations;
        track_hot_allocations = true;
        for (std::size_t frame = 0U; frame < 64U; ++frame) {
            clock_words[0U] = std::bit_cast<std::uint32_t>(static_cast<float>(frame));
            all_valid = bool(clock.value()->update(clock_inputs)) && all_valid;
        }
        track_hot_allocations = false;
        check(all_valid && hot_allocations == before_allocations,
            "repeated live numeric updates perform zero heap allocations");
        check(!clock.value()->update({}) && !clock.value()->instance.valid, "missing later input invalidates the complete surface");
    }
    // Per-entity team colour (Colorization): a per-instance uniform fed from the entity's colour, else the authored value,
    // else the effect's own declared default; never an invented colour.
    {
        auto colour_owner = generation(false, false, true);
        const auto instance_value = [](const route::Surface& surface) -> const assets::Vec4f* {
            return surface.instance.parameters.empty() ? nullptr : std::get_if<assets::Vec4f>(&surface.instance.parameters[0U].value);
        };
        auto defaulted = route::bind(colour_owner, "Engine/Invented.fx", {}, {}, resolve);
        check(defaulted && defaulted.value() && defaulted.value()->instance.material.bindings.empty()
            && defaulted.value()->instance.parameters.size() == 1U,
            "a colorizing program writes its colour through a per-instance uniform, never the shared material");
        if (defaulted && defaulted.value()) {
            const auto* standing = instance_value(*defaulted.value());
            check(standing && standing->x == 1.0F && standing->w == 1.0F,
                "an entity without a team colour and without an authored value keeps the effect's declared default");
            check(bool(defaulted.value()->update({}, std::array{0.2F, 0.4F, 0.6F})), "a stored team colour updates the surface");
            const auto* tinted = instance_value(*defaulted.value());
            check(tinted && tinted->x == 0.2F && tinted->y == 0.4F && tinted->z == 0.6F && tinted->w == 1.0F,
                "the entity's stored team colour reaches the Colorization register unchanged, alpha one");
            check(bool(defaulted.value()->update({}, std::array{0.9F, 0.8F, 0.7F})),
                "the next entity of the same asset takes its own colour");
            const auto* second = instance_value(*defaulted.value());
            check(second && second->x == 0.9F && second->y == 0.8F && second->z == 0.7F, "colours do not stick between entities");
            check(bool(defaulted.value()->update({})), "an entity whose colour was cleared updates without one");
            const auto* cleared = instance_value(*defaulted.value());
            check(cleared && cleared->x == 1.0F && cleared->w == 1.0F, "a cleared colour returns to the declared default, not the last colour");
            check(!defaulted.value()->update({}, std::array{std::nanf(""), 0.0F, 0.0F}) && !defaulted.value()->instance.valid,
                "a non-finite team colour invalidates the surface instead of drawing garbage");
        }
        const std::array authored{assets::MaterialParameter{"Colorization", assets::ParameterKind::vector4, assets::Vec4f{0.5F, 0.25F, 0.125F, 1.0F}}};
        auto from_mesh = route::bind(colour_owner, "Engine/Invented.fx", authored, {}, resolve);
        check(from_mesh && from_mesh.value(), "a mesh that authors Colorization binds");
        if (from_mesh && from_mesh.value()) {
            const auto* standing = instance_value(*from_mesh.value());
            check(standing && standing->x == 0.5F && standing->y == 0.25F && standing->z == 0.125F,
                "an entity without a team colour keeps the mesh's authored Colorization");
            check(bool(from_mesh.value()->update({}, std::array{0.2F, 0.4F, 0.6F})), "team colour replaces an authored Colorization");
            const auto* owned = instance_value(*from_mesh.value());
            check(owned && owned->x == 0.2F && owned->z == 0.6F, "the owner's colour wins over the authored value");
            check(bool(from_mesh.value()->update({})), "authored value returns when the colour is cleared");
            const auto* back = instance_value(*from_mesh.value());
            check(back && back->x == 0.5F && back->z == 0.125F, "the authored value is restored, never lost to a colour update");
            bool all_valid = true;
            const auto before_allocations = hot_allocations;
            track_hot_allocations = true;
            for (std::size_t frame = 0U; frame < 64U; ++frame)
                all_valid = bool(from_mesh.value()->update({}, std::array{static_cast<float>(frame) / 64.0F, 0.5F, 0.25F})) && all_valid;
            track_hot_allocations = false;
            check(all_valid && hot_allocations == before_allocations, "repeated per-entity colour updates perform zero heap allocations");
        }
        auto plain = route::bind(owner, "Engine/Invented.fx", {}, {}, resolve);
        if (plain && plain.value()) {
            check(bool(plain.value()->update({}, std::array{0.2F, 0.4F, 0.6F})) && plain.value()->instance.parameters.empty(),
                "a program without Colorization ignores a supplied team colour");
        }
    }
    auto retained_owner = generation(); std::weak_ptr<activation::Generation> weak = retained_owner;
    auto retained = route::bind(retained_owner, "Engine/Invented.fx", {}, {}, resolve); retained_owner.reset();
    check(retained && retained.value() && !weak.expired(), "a surface pins the admitted mod generation across switching");
    if (retained) retained.value().reset();
    check(weak.expired(), "last surface release drops its old generation pin");
}
} // namespace
int main() { controls(); return checks.finish(); }
