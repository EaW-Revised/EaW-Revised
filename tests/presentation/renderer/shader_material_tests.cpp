#include "eawr/presentation/shader_material.hpp"
#include "../../support/check.hpp"

#include <deque>
#include <iostream>
#include <bit>
#include <array>
#include <tuple>

namespace {
using namespace eawr;
namespace material = presentation::shader_material;
namespace runtime = presentation::shader_runtime;
testing::Checker checks;
void check(bool condition, std::string_view message) { checks.check(condition, message, std::cerr); }
struct Fixture final {
    assets::EffectView effect;
    runtime::StageArtifact vertex, fragment;
    presentation::shader_techniques::PassBoundary pass;
    std::vector<std::byte> defaults;
    Fixture() {
        vertex.stage = assets::EffectProgramStage::vertex;
        fragment.stage = assets::EffectProgramStage::pixel;
        vertex.source_major = fragment.source_major = 3U;
        vertex.identity.selected_variants = fragment.identity.selected_variants = {runtime::VariantToken::desktop_glsl_330,
            runtime::VariantToken::preserve_clip_depth, runtime::VariantToken::preserve_vertex_y,
            runtime::VariantToken::uniform_blocks, runtime::VariantToken::combine_image_samplers};
        vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        assets::EffectProgram vp; vp.stage = vertex.stage; vp.major = 3U;
        assets::EffectProgram fp; fp.stage = fragment.stage; fp.major = 3U;
        effect.programs = {vp, fp};
        assets::EffectShaderAssignment va; va.stage = vertex.stage; va.kind = assets::EffectShaderAssignmentKind::program; va.descriptor = 0U;
        assets::EffectShaderAssignment fa; fa.stage = fragment.stage; fa.kind = assets::EffectShaderAssignmentKind::program; fa.descriptor = 1U;
        pass.vertex = va; pass.pixel = fa;
        for (const auto& state : presentation::shader_states::render_defaults(true))
            pass.render_state.push_back({state.field, state.literal, {}});
        runtime::ReflectedType vector4; vector4.scalar = runtime::ScalarKind::floating;
        vector4.bit_width = 32U; vector4.vector_width = 4U;
        runtime::ReflectedType vector2 = vector4; vector2.vector_width = 2U;
        vertex.reflection.types = fragment.reflection.types = {vector4, vector2};
        runtime::ReflectedInterface p; p.direction = runtime::InterfaceDirection::input;
        p.emitted_name = "p"; p.location = 0U; p.type = 0U;
        p.source.availability = runtime::AssociationAvailability::public_backend_metadata;
        p.source.semantic = runtime::D3dSemanticIdentity{0U, 0U, "POSITION"};
        runtime::ReflectedInterface uv; uv.direction = runtime::InterfaceDirection::output;
        uv.emitted_name = "uv"; uv.location = 0U; uv.type = 1U;
        vertex.reflection.interfaces = {p, uv};
        uv.direction = runtime::InterfaceDirection::input;
        runtime::ReflectedInterface color; color.direction = runtime::InterfaceDirection::output;
        color.emitted_name = "result"; color.location = 0U; color.type = 0U;
        fragment.reflection.interfaces = {uv, color};
    }
    void numeric(bool engine, bool object = false, std::string_view name = "Tint") {
        assets::EffectType parameter;
        parameter.kind = assets::EffectValueKind::floating; parameter.rows = 1U; parameter.columns = engine && !object ? 1U : 4U;
        parameter.value_class = engine && !object ? assets::EffectValueCategory::scalar : assets::EffectValueCategory::vector;
        parameter.name = name; parameter.semantic = engine ? (object ? "LIGHT_SCALE" : "TIME") : "";
        effect.types.push_back(parameter);
        for (std::uint32_t i = 0U; i < parameter.columns; ++i) {
            const auto bits = std::bit_cast<std::uint32_t>(static_cast<float>(i + 1U));
            for (unsigned shift = 0U; shift < 32U; shift += 8U) defaults.push_back(static_cast<std::byte>(bits >> shift));
        }
        assets::EffectValue value; value.type = 0U; value.bytes = defaults;
        effect.values.push_back(value); effect.parameters.push_back({0U, 0U, {}});
        assets::EffectConstantType type;
        type.kind = static_cast<std::uint16_t>(assets::EffectValueKind::floating);
        type.value_class = static_cast<std::uint16_t>(parameter.value_class);
        type.rows = 1U; type.columns = static_cast<std::uint16_t>(parameter.columns); type.elements = 1U;
        effect.programs[0U].constant_types.push_back(type);
        assets::EffectConstant constant;
        constant.name = name; constant.register_set = assets::EffectRegisterSet::floating4;
        constant.register_count = 1U; constant.parameter = 0U;
        effect.programs[0U].constants.push_back(constant);
        vertex.glsl = "layout(binding=0,set=0,std140) uniform Constants {vec4 rows[1];} bank;"
            "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p*bank.rows[0];uv=p.xy;}";
        runtime::ReflectedType block; block.kind = runtime::TypeKind::structure;
        runtime::TypeMember member; member.name = "rows"; member.type = 3U; member.byte_offset = 0U;
        block.members.push_back(member);
        auto array = vertex.reflection.types[0U]; array.array_dimensions.push_back({1U, {}}); array.array_stride = 16U;
        vertex.reflection.types.push_back(block); vertex.reflection.types.push_back(array);
        runtime::ReflectedResource resource;
        resource.kind = runtime::ResourceKind::uniform_buffer; resource.type = 2U; resource.emitted_name = "bank";
        resource.binding = runtime::BindingPoint{0U, 0U};
        resource.source_register = runtime::SourceRegister{runtime::RegisterKind::float_constant_bank, 0U, 0U};
        vertex.reflection.resources.push_back(resource);
    }
    void sampler() {
        assets::EffectType type; type.name = "Sampler"; type.kind = assets::EffectValueKind::sampler_2d;
        type.value_class = assets::EffectValueCategory::object; effect.types.push_back(type);
        type.name = "Image"; type.kind = assets::EffectValueKind::texture; effect.types.push_back(type);
        assets::EffectValue sampled; sampled.type = 0U; sampled.sampler_elements.resize(1U);
        sampled.sampler_elements[0U].states.push_back(0U); effect.values.push_back(sampled);
        assets::EffectValue image; image.type = 1U; image.object_slots.push_back(1U); effect.values.push_back(image);
        assets::EffectValue assignment; assignment.type = 1U; assignment.initializer = 0U; effect.values.push_back(assignment);
        effect.parameters = {{0U, 0U, {}}, {1U, 0U, {}}};
        assets::EffectInitializer initializer; initializer.kind = assets::EffectInitializerKind::parameter_reference;
        initializer.parameter = 1U; effect.initializers.push_back(initializer);
        for (const char c : std::string_view("invented\0", 9U)) defaults.push_back(static_cast<std::byte>(c));
        assets::EffectObject object; object.kind = assets::EffectValueKind::texture; object.has_payload = true; object.bytes = defaults;
        effect.objects.emplace_back(); effect.objects.push_back(object); effect.states.push_back({164U, 256U, 2U, {}, 0U});
        assets::EffectConstantType reflected; reflected.kind = 12U; reflected.value_class = 4U; reflected.elements = 1U;
        effect.programs[1U].constant_types.push_back(reflected);
        assets::EffectConstant constant; constant.name = "Sampler"; constant.register_set = assets::EffectRegisterSet::sampler;
        constant.register_index = 3U; constant.register_count = 1U; constant.parameter = 0U;
        effect.programs[1U].constants.push_back(constant);
        fragment.glsl = "uniform sampler2D sampled; layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(texture(sampled,uv).rgb,1.0);}";
        runtime::ReflectedType combined; combined.kind = runtime::TypeKind::sampled_image;
        runtime::ImageType image_type; image_type.dimension = runtime::ImageDimension::d2; combined.image = image_type;
        fragment.reflection.types.push_back(combined);
        runtime::ReflectedResource resource; resource.kind = runtime::ResourceKind::combined_sampler;
        resource.type = 2U; resource.emitted_name = "sampled"; fragment.reflection.resources.push_back(resource);
        resource.kind = runtime::ResourceKind::separate_sampler;
        resource.emitted_name = "source_sampler";
        resource.source_register = runtime::SourceRegister{runtime::RegisterKind::sampler, 0U, 3U};
        fragment.reflection.resources.push_back(resource); fragment.reflection.combined_samplers.push_back({0U, 0U, 1U});
    }
    auto assemble(material::Limits limits = {}) const { return material::assemble(effect, vertex, fragment, pass, limits); }
};
void contracts() {
    Fixture builtin;
    builtin.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p;gl_PointSize=1.0;uv=p.xy;}";
    const auto builtin_program = builtin.assemble();
    check(builtin_program && builtin_program.value().material.program.find("POINT_SIZE") == std::string::npos,
        "producer-default point size stays local so triangle stages retain triangle rasterization");
    // The baseline (counter-clockwise) source culling is Godot back culling, the mode every hand adapter draws the same
    // uploaded meshes with; the opposite mapping drew hulls inside-out and a planet not at all on the rig (legacy #3824).
    check(builtin_program && builtin_program.value().material.program.find("cull_back") != std::string::npos
        && builtin_program.value().material.program.find("cull_front") == std::string::npos,
        "baseline source culling is Godot back culling, as for the hand adapters on the same uploaded meshes");
    builtin.vertex.glsl.replace(builtin.vertex.glsl.find("gl_PointSize=1.0"), 16U, "gl_PointSize=2.0");
    const auto builtin_refusal = builtin.assemble();
    check(!builtin_refusal && builtin_refusal.error().message.find("builtin=gl_PointSize stage=vertex direction=output type=float") != std::string::npos
        && builtin_refusal.error().message.find("written=1") != std::string::npos,
        "builtin refusal identifies the exact stage, port, type and component usage");
    Fixture builtin_read;
    builtin_read.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p;gl_PointSize=1.0;gl_Position.x=gl_PointSize;uv=p.xy;}";
    check(!builtin_read.assemble(), "point-size reads remain outside the bounded builtin policy");
    Fixture depth;
    depth.fragment.glsl = "layout(location=0) out vec4 result;void main(){result=vec4(1.0);gl_FragDepth=0.5;}";
    check(!depth.assemble(), "unqualified fragment depth output still refuses");
    Fixture fixture;
    auto program = fixture.assemble();
    check(bool(program), "qualified reflected stages assemble into an owned complete spatial program");
    if (!program) { std::cerr << program.error().message << '\n'; return; }
    check(!(program.value().vertex_semantics & ~material::vertex_semantic_bit(material::usage_position, 0U)),
        "position-only stages read no other vertex channel");
    for (const auto usage : {3U, 6U, 7U}) {
        Fixture vectors;
        vectors.vertex.glsl = "layout(location=0) in vec3 p;layout(location=0) out vec2 uv;void main(){gl_Position=vec4(p,1.0);uv=p.xy;}";
        auto vector3 = vectors.vertex.reflection.types[0U]; vector3.vector_width = 3U;
        vectors.vertex.reflection.types.push_back(vector3);
        vectors.vertex.reflection.interfaces[0U].type = 2U;
        vectors.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{usage, 0U, {}};
        const auto extended = vectors.assemble();
        check(extended && extended.value().vertex_semantics == material::vertex_semantic_bit(usage, 0U)
            && !(extended.value().vertex_semantics & ~material::carried_vertex_semantics),
            "typed authored-vector usage is recorded and carried by the shared upload");
        check(extended && extended.value().material.authored_binormals == (usage == 7U),
            "only a binormal read asks the upload for the CUSTOM0 binormal channel");
    }
    Fixture colors;
    colors.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{10U, 0U, "COLOR"};
    const auto color_program = colors.assemble();
    check(color_program && color_program.value().vertex_semantics == material::vertex_semantic_bit(10U, 0U)
        && !(color_program.value().vertex_semantics & ~material::carried_vertex_semantics),
        "colour 0 is carried by the upload's packed colour channel (the original packs it the same way, S-34)");
    check(color_program && !color_program.value().material.authored_binormals,
        "a colour read asks for no extra upload channel");
    Fixture second_colour;
    second_colour.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{10U, 1U, "COLOR"};
    check(!second_colour.assemble(), "a second colour set is not carried and refuses");
    Fixture secondary_uv;
    secondary_uv.vertex.glsl = "layout(location=0) in vec2 p;layout(location=0) out vec2 uv;void main(){gl_Position=vec4(p,0.0,1.0);uv=p;}";
    secondary_uv.vertex.reflection.interfaces[0U].type = 1U;
    secondary_uv.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 1U, "TEXCOORD"};
    const auto secondary_program = secondary_uv.assemble();
    check(secondary_program && (secondary_program.value().vertex_semantics & ~material::carried_vertex_semantics),
        "secondary UV usage retains its missing renderer channel requirement");
    check(program.value().material.route == presentation::MaterialRoute::modern_spatial,
        "wrapper uses the production modern material route");
    const auto source = program.value().material.program;
    check(source.find("POSITION = eawr_va2") != std::string::npos
        && source.find("eawr_lower_fragment(") != std::string::npos, "both lowered fragments execute through stage entry points");
    check(source.find("ALPHA =") == std::string::npos, "opaque baseline does not opt into Godot transparency");
    check(source.find("POSITION.y *= sign(PROJECTION_MATRIX[1][1])") != std::string::npos
        && source.find("1.0 * POSITION.w + -2.0 * POSITION.z") != std::string::npos
        && source.find("1.0 * POSITION.w + -1.0 * POSITION.z") != std::string::npos,
        "direct clip outputs follow the active projection Y orientation and both reversed depth intervals");
    // A shadow pass runs the same vertex stage with the light's (orthographic) matrices: the camera-derived clip position would
    // leave the surface out of its own shadow map, so that pass takes the engine's transform of the vertex (legacy #3824).
    check(source.find("if (abs(PROJECTION_MATRIX[2][3]) < 0.5) {") != std::string::npos
        && source.find("POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0);") != std::string::npos
        && source.find("vec4(VERTEX, 1.0);\n    } else {\n        POSITION = eawr_va2") != std::string::npos
        && source.find("if (abs(PROJECTION_MATRIX[2][3]) < 0.5) {") < source.find("POSITION = eawr_va2"),
        "a shadow pass (orthographic projection) writes the engine's own position, the scene camera's clip position stays for the camera passes");
    constexpr std::array<float, 3U> input_depth{0.0F, 0.5F, 1.0F};
    for (const bool compatibility : {false, true}) {
        const auto policy = material::clip_depth_transform(compatibility);
        const std::array<float, 3U> expected{1.0F, compatibility ? 0.0F : 0.5F, compatibility ? -1.0F : 0.0F};
        for (std::size_t i = 0U; i < input_depth.size(); ++i) for (const float w : {0.5F, 2.0F}) {
            const auto mapped = (static_cast<float>(policy.z_scale) * input_depth[i] * w
                + static_cast<float>(policy.w_scale) * w) / w;
            check(mapped == expected[i], "D3D near/mid/far depth maps to the target reversed interval for varying w");
        }
    }
    check(source.find("eawr_link_0") != std::string::npos, "varyings link by reflected location independently of source names");
    const auto again = fixture.assemble();
    check(again && again.value().material.program == source, "assembly is deterministic");
    auto instance = material::make_instance(program.value());
    check(bool(material::update(program.value(), {}, instance)) && instance.valid, "prepared empty updates execute without compiler work");
    fixture.vertex.glsl.clear();
    check(program.value().material.program == source, "complete program owns its generated bytes");

    Fixture no_association;
    no_association.vertex.reflection.interfaces[0U].source = {};
    const auto missing = no_association.assemble();
    check(!missing && missing.error().message.find("qualified source semantic") != std::string::npos,
        "current backend's unavailable source association refuses rather than guessing from location/name");
    Fixture mismatch;
    mismatch.fragment.reflection.interfaces[0U].location = 2U;
    check(!mismatch.assemble(), "lowered and reflected interfaces must agree");
    Fixture semantic;
    semantic.vertex.reflection.interfaces[0U].source.semantic->usage = 99U;
    check(!semantic.assemble(), "unknown source semantics refuse");
    Fixture states;
    states.pass.render_state[0U].initial = presentation::shader_states::DepthMode::disabled;
    check(!states.assemble(), "nonbaseline state does not silently become an opaque material");
    states.pass.render_state.clear();
    check(!states.assemble(), "missing state prerequisites refuse");
    Fixture alpha;
    alpha.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
        "void main(){result=vec4(uv,0.0,uv.x);}";
    const auto dynamic_alpha = alpha.assemble();
    check(dynamic_alpha && dynamic_alpha.value().material.pass == presentation::RenderPass::opaque
        && dynamic_alpha.value().material.program.find("ALPHA") == std::string::npos,
        "an opaque pass does not carry its output alpha: nothing realized reads the alpha channel");
    Fixture cleanup; cleanup.pass.cleanup = true;
    check(!cleanup.assemble(), "cleanup is never uploaded as geometry");
    // #3824: render-state variants of the translated material.
    using presentation::shader_states::Field;
    using presentation::shader_states::BlendFactor;
    const auto set_state = [](Fixture& fixture, Field field, presentation::shader_states::Literal literal) {
        for (auto& state : fixture.pass.render_state) if (state.field == field) state.initial = literal;
    };
    const auto blended = [&](BlendFactor source, BlendFactor destination) {
        Fixture fixture;
        fixture.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(fixture, Field::blend_enabled, true);
        set_state(fixture, Field::blend_source, source);
        set_state(fixture, Field::blend_destination, destination);
        return fixture;
    };
    const auto has = [](const auto& program, std::string_view text) { return program.value().material.program.find(text) != std::string::npos; };
    {
        auto fixture = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        const auto program = fixture.assemble();
        check(program && has(program, "blend_mix") && has(program, "depth_draw_always") && has(program, "ALPHA = eawr_fa")
                && program.value().material.pass == presentation::RenderPass::transparent,
            "source alpha over inverse source alpha becomes a blend_mix transparent material that keeps depth writes");
        auto fx1 = blended(BlendFactor::source_alpha, BlendFactor::one);
        set_state(fx1, Field::depth_write, false);
        const auto additive = fx1.assemble();
        check(additive && has(additive, "blend_add") && has(additive, "depth_draw_never") && has(additive, "ALPHA = eawr_fa"),
            "source alpha plus one becomes blend_add and a depth-write-off state becomes depth_draw_never");
        auto fx2 = blended(BlendFactor::one, BlendFactor::one);
        const auto one_one = fx2.assemble();
        check(one_one && has(one_one, "blend_add") && has(one_one, "ALPHA = 1.0"),
            "one plus one ignores the stage alpha under blend_add");
        auto fx3 = blended(BlendFactor::inverse_destination_color, BlendFactor::one);
        const auto multiply = fx3.assemble();
        check(!multiply && multiply.error().code == material::diagnostic_codes::state
                && multiply.error().message.find("blend state has no translated variant") != std::string::npos,
            "an unsupported factor pair still refuses, naming the pair");
        for (const auto& [source, destination] : {std::tuple{BlendFactor::zero, BlendFactor::source_color},
                 std::tuple{BlendFactor::destination_color, BlendFactor::zero}}) {
            auto product = blended(source, destination);
            const auto program = product.assemble();
            check(program && has(program, "blend_mul") && has(program, "ALPHA = 1.0") && has(program, "clamp(")
                    && !has(program, "* 2.0") && program.value().material.pass == presentation::RenderPass::transparent,
                "a destination-times-source colour pair becomes blend_mul with saturated source colour and alpha 1");
        }
        auto doubled = blended(BlendFactor::destination_color, BlendFactor::source_color);
        const auto twice = doubled.assemble();
        check(!twice && twice.error().code == material::diagnostic_codes::state
                && twice.error().message.find("blend state has no translated variant") != std::string::npos,
            "destination plus source colour (twice the product, clamped at one by the original target) refuses: the float scene buffer would keep the excess");
        auto fx4 = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        set_state(fx4, Field::blend_enabled, false);
        const auto disabled = fx4.assemble();
        check(disabled && disabled.value().material.pass == presentation::RenderPass::opaque
                && disabled.value().material.program.find("blend_") == std::string::npos,
            "factors set while blending is off stay opaque and do not turn the stage alpha into a blend");
        Fixture opaque_factors;
        set_state(opaque_factors, Field::blend_source, BlendFactor::source_alpha);
        set_state(opaque_factors, Field::blend_destination, BlendFactor::inverse_source_alpha);
        const auto opaque = opaque_factors.assemble();
        check(opaque && !has(opaque, "blend_") && opaque.value().material.pass == presentation::RenderPass::opaque,
            "factors set while blending is off admit an opaque material");
        // A blend switch set by a parameter becomes two materials; the evaluated parameter picks one per instance.
        const auto switched = [&](std::uint32_t initial, BlendFactor source, BlendFactor destination) {
            Fixture fixture;
            fixture.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
                "void main(){result=vec4(uv,0.0,1.0);}";
            assets::EffectType flag; flag.kind = assets::EffectValueKind::boolean; flag.rows = 1U; flag.columns = 1U;
            flag.value_class = assets::EffectValueCategory::scalar; flag.name = "Blend";
            fixture.effect.types.push_back(flag);
            for (unsigned shift = 0U; shift < 32U; shift += 8U) fixture.defaults.push_back(static_cast<std::byte>((initial >> shift) & 0xFFU));
            assets::EffectValue value; value.type = 0U; value.bytes = fixture.defaults;
            fixture.effect.values.push_back(value); fixture.effect.parameters.push_back({0U, 0U, {}});
            // The state's own value is an alias of the parameter, as the effect compiler stores a parameter-set state.
            assets::EffectValue alias; alias.type = 0U; alias.initializer = 0U; fixture.effect.values.push_back(alias);
            assets::EffectInitializer link; link.kind = assets::EffectInitializerKind::parameter_reference;
            link.value = 1U; link.parameter = 0U; fixture.effect.initializers.push_back(link);
            fixture.effect.states.push_back({0U, 0U, 1U, {}, 0U});
            presentation::shader_states::Assignment assignment;
            assignment.field = Field::blend_enabled; assignment.domain = presentation::shader_states::Domain::boolean;
            assignment.state = 0U; assignment.value = 1U; assignment.source_kind = assets::EffectValueKind::boolean; assignment.parameter = 0U;
            fixture.pass.assignments.assignments.push_back(assignment);
            fixture.pass.assignments.state_order.push_back(0U);
            fixture.pass.assignments.requires_evaluation = true;
            for (auto& state : fixture.pass.render_state) if (state.field == Field::blend_enabled) { state.initial.reset(); state.assigned = assignment; }
            set_state(fixture, Field::blend_source, source);
            set_state(fixture, Field::blend_destination, destination);
            return fixture;
        };
        auto choice_on = switched(1U, BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        const auto choice = choice_on.assemble();
        check(choice && choice.value().blend_state && !has(choice, "blend_") && choice.value().material.pass == presentation::RenderPass::opaque
                && choice.value().blend_on_program.find("blend_mix") != std::string::npos
                && choice.value().blend_on_pass == presentation::RenderPass::transparent,
            "a parameter-set blend switch assembles an opaque material and a blend_mix material");
        if (choice) {
            auto instance = material::make_instance(choice.value());
            check(material::update(choice.value(), {}, instance) && instance.blend_on && instance.material.program == choice.value().blend_on_program
                    && instance.material.pass == presentation::RenderPass::transparent,
                "a blend parameter defaulting on selects the blend material per instance");
            // An override turns it off again; the same buffers are reused.
            const std::array<std::uint32_t, 1U> off{0U};
            const std::array<presentation::shader_evaluation::ParameterInput, 1U> inputs{{{0U, {assets::EffectValueKind::boolean, off}}}};
            check(material::update(choice.value(), {inputs, {}}, instance) && !instance.blend_on
                    && instance.material.program == choice.value().material.program
                    && instance.material.pass == presentation::RenderPass::opaque,
                "a blend parameter set off selects the opaque material");
        }
        auto choice_off = switched(0U, BlendFactor::source_alpha, BlendFactor::one);
        const auto choice_additive = choice_off.assemble();
        check(choice_additive && choice_additive.value().blend_on_program.find("blend_add") != std::string::npos,
            "a parameter-set blend switch carries the authored factors into its blend-on material");
        auto choice_bad = switched(1U, BlendFactor::inverse_destination_color, BlendFactor::one);
        const auto choice_refused = choice_bad.assemble();
        check(!choice_refused && choice_refused.error().message.find("blend state has no translated variant") != std::string::npos,
            "a parameter-set blend switch whose factors have no variant still refuses naming the pair");
        Fixture tested;
        tested.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(tested, Field::alpha_test, true);
        set_state(tested, Field::alpha_compare, presentation::shader_states::Compare::greater);
        set_state(tested, Field::alpha_reference, std::uint32_t{128U});
        const auto alpha_tested = tested.assemble();
        check(alpha_tested && has(alpha_tested, "discard") && has(alpha_tested, "128.0 / 255.0")
                && alpha_tested.value().material.pass == presentation::RenderPass::alpha_tested,
            "an alpha test becomes a discard in an alpha-tested material");
        check(alpha_tested && has(alpha_tested, "ALPHA_SCISSOR_THRESHOLD") && !has(alpha_tested, "blend_"),
            "an alpha-tested material without blending writes a scissor threshold, so Godot keeps it in the opaque pass with depth");
        // The test reads the stage's own alpha (the register local), never the ALPHA output that a blend may force to one.
        check(alpha_tested && has(alpha_tested, ".a > 128.0 / 255.0") && !has(alpha_tested, "ALPHA > "),
            "the alpha test compares the stage alpha");
        auto tested_one_one = blended(BlendFactor::one, BlendFactor::one);
        tested_one_one.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(tested_one_one, Field::alpha_test, true);
        set_state(tested_one_one, Field::alpha_compare, presentation::shader_states::Compare::greater);
        set_state(tested_one_one, Field::alpha_reference, std::uint32_t{128U});
        const auto one_one_tested = tested_one_one.assemble();
        check(one_one_tested && has(one_one_tested, "blend_add") && has(one_one_tested, "ALPHA = 1.0")
                && has(one_one_tested, ".a > 128.0 / 255.0") && !has(one_one_tested, "ALPHA > ")
                && !has(one_one_tested, "ALPHA_SCISSOR_THRESHOLD"),
            "one plus one with an alpha test tests the stage alpha, not the forced blend alpha, and stays a blended pass");
        Fixture culled;
        set_state(culled, Field::cull, presentation::shader_states::Cull::none);
        const auto no_cull = culled.assemble();
        check(no_cull && has(no_cull, "cull_disabled"), "no culling maps to cull_disabled");
        Fixture clockwise_culled;
        set_state(clockwise_culled, Field::cull, presentation::shader_states::Cull::clockwise);
        const auto clockwise = clockwise_culled.assemble();
        check(clockwise && has(clockwise, "cull_front") && !has(clockwise, "cull_back"), "source clockwise culling maps to front culling");
        Fixture depth_off;
        set_state(depth_off, Field::depth_write, false);
        const auto no_depth = depth_off.assemble();
        check(no_depth && has(no_depth, "depth_draw_never") && no_depth.value().material.pass == presentation::RenderPass::opaque,
            "an opaque material may switch depth writes off");
        // #3824: varyings without layout qualifiers link by the reflected location, and widths may differ.
        Fixture unlocated;
        unlocated.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        unlocated.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        const auto without_layout = unlocated.assemble();
        check(without_layout && has(without_layout, "eawr_link_0"), "varyings without layout qualifiers link by their reflected location");
        // A pixel input and a vertex output with the same semantic link although their register numbers differ (shader model 3).
        Fixture by_semantic;
        by_semantic.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        by_semantic.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        by_semantic.vertex.reflection.interfaces[1U].location = 3U;
        by_semantic.vertex.reflection.interfaces[1U].source.availability = runtime::AssociationAvailability::public_backend_metadata;
        by_semantic.vertex.reflection.interfaces[1U].source.semantic = runtime::D3dSemanticIdentity{5U, 2U, "TEXCOORD"};
        by_semantic.fragment.reflection.interfaces[0U].location = 0U;
        by_semantic.fragment.reflection.interfaces[0U].source.availability = runtime::AssociationAvailability::public_backend_metadata;
        by_semantic.fragment.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 2U, "TEXCOORD"};
        check(bool(by_semantic.assemble()), "interpolators with the same semantic link across different register numbers");
        // Same register number on both sides, so only the semantic can keep this pair apart.
        by_semantic.vertex.reflection.interfaces[1U].location = 0U;
        by_semantic.fragment.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 3U, "TEXCOORD"};
        const auto other_semantic = by_semantic.assemble();
        check(!other_semantic && other_semantic.error().message.find("do not link") != std::string::npos,
            "interpolators with different semantics do not link even at the same register number");
        Fixture wide;
        wide.vertex.glsl = "layout(location=0) in vec4 p; out vec4 uv; void main(){gl_Position=p; uv=p;}";
        wide.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        wide.vertex.reflection.interfaces[1U].type = 0U;
        const auto padded = wide.assemble();
        check(padded && has(padded, "varying vec4 eawr_link_0") && has(padded, "eawr_link_0.xy"),
            "a fragment that reads fewer components than the vertex stage wrote links through the wider varying");
        Fixture narrow;
        narrow.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        narrow.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv.zw,0.0,1.0);}";
        narrow.fragment.reflection.interfaces[0U].type = 0U;
        const auto unwritten = narrow.assemble();
        // The vertex stage wrote .xy only; the fragment reads .zw, which nothing wrote: a genuinely undefined read.
        check(!unwritten, "reading a component the vertex stage never wrote still refuses to link");
        Fixture narrow_ok;
        narrow_ok.vertex.glsl = narrow.vertex.glsl;
        narrow_ok.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv.xy,0.0,1.0);}";
        narrow_ok.fragment.reflection.interfaces[0U].type = 0U;
        check(bool(narrow_ok.assemble()), "a fragment that reads only the components the vertex stage wrote links");
        // The whole-register move of a three-component vertex output is not a use of its fourth component (mask 7 vs 15).
        Fixture moved;
        moved.vertex.glsl = "layout(location=0) in vec4 p; out vec3 uv; void main(){gl_Position=p; uv=p.xyz;}";
        moved.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){vec4 t=uv; result=vec4(t.xyz,1.0);}";
        moved.fragment.reflection.interfaces[0U].type = 0U;
        auto vector3_out = moved.vertex.reflection.types[0U]; vector3_out.vector_width = 3U;
        moved.vertex.reflection.types.push_back(vector3_out);
        moved.vertex.reflection.interfaces[1U].type = static_cast<std::uint32_t>(moved.vertex.reflection.types.size() - 1U);
        check(bool(moved.assemble()), "a whole-register move whose unwritten component is never used links");
        Fixture used;
        used.vertex = moved.vertex;
        used.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){vec4 t=uv; result=t;}";
        used.fragment.reflection.interfaces[0U].type = 0U;
        const auto used_result = used.assemble();
        check(!used_result && used_result.error().message.find("never wrote") != std::string::npos,
            "an unwritten component that reaches the output refuses with the reason");
        // A partial-write merge keeps the other component undefined; using that component for real still refuses.
        Fixture merge;
        merge.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(r0.xyz, r0.w); result = vec4(r0.xyz, 1.0);}";
        merge.fragment.reflection.interfaces[0U].location = 0U;
        const auto merged = merge.assemble();
        check(bool(merged), "a partial-write merge that carries an unassigned component is a data movement, not a read");
        Fixture alpha_unwritten;
        alpha_unwritten.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(r0.xyz, r0.w); result = r0;}";
        check(!alpha_unwritten.assemble(), "a colour output whose alpha nothing wrote is refused, not defaulted");
        // An ordinary assignment replaces the components it writes, so an undefined source component leaves the
        // destination component undefined whatever it held before.
        Fixture overwritten;
        overwritten.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0; vec4 r1;"
            "void main(){r0 = vec4(1.0); r1.xyz = vec3(uv,0.0); r0 = r1; result = r0;}";
        overwritten.fragment.reflection.interfaces[0U].location = 0U;
        check(!overwritten.assemble(), "a full overwrite by a partly undefined source leaves the destination undefined");
        Fixture overwritten_swizzle;
        overwritten_swizzle.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0; vec4 r1;"
            "void main(){r0 = vec4(1.0); r1.xyz = vec3(uv,0.0); r0.xyz = r1.xyw; result = vec4(r0.xyz, 1.0);}";
        overwritten_swizzle.fragment.reflection.interfaces[0U].location = 0U;
        check(!overwritten_swizzle.assemble(), "a swizzled overwrite by an undefined component leaves that component undefined");
        Fixture redefined;
        redefined.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(uv,0.0,1.0); result = r0;}";
        redefined.fragment.reflection.interfaces[0U].location = 0U;
        check(bool(redefined.assemble()), "a full overwrite by a defined source defines every component again");
    }
    Fixture wrong_program; wrong_program.vertex.compiled_stage.push_back(std::byte{1U});
    check(!wrong_program.assemble(), "pass and translated program bytes must match");
    Fixture remapped_depth; remapped_depth.vertex.identity.selected_variants[1U] = runtime::VariantToken::fixup_clip_depth;
    check(!remapped_depth.assemble(), "already-remapped GL depth cannot enter a wrapper expecting preserved D3D depth");
    Fixture budget;
    check(!budget.assemble({.source_bytes = 8U}), "source generation obeys its budget");
    check(!budget.assemble({.ports = 1U}), "interface metadata obeys its budget");
    Fixture numeric; numeric.numeric(false);
    const auto numeric_program = numeric.assemble();
    check(bool(numeric_program), "typed material defaults reconcile with reflected constant-bank offsets");
    if (numeric_program) {
        check(numeric_program.value().parameters.size() == 1U
            && numeric_program.value().parameters[0U].name == "Tint",
            "used authored numeric recipes retain their actual parameter names");
        auto values = material::make_instance(numeric_program.value());
        check(bool(material::update(numeric_program.value(), {}, values)), "P5 material default update");
        const auto* tint = std::get_if<assets::Vec4f>(&values.material.bindings[0U].value);
        check(tint && tint->x == 1.0F && tint->w == 4.0F, "P5 register words bind to the generated uniform");
        const auto* storage = values.vertex.words.data();
        check(bool(material::update(numeric_program.value(), {}, values)) && storage == values.vertex.words.data(),
            "repeated numeric updates retain their output storage");
    }
    // The engine-fed team colour (the parameter named Colorization) is read per instance, so one asset serves every team.
    Fixture colorized; colorized.numeric(false, false, "Colorization");
    const auto colorized_program = colorized.assemble();
    check(bool(colorized_program), "a program that reads Colorization assembles");
    if (colorized_program) {
        const auto& program = colorized_program.value();
        check(program.colorization && *program.colorization == 0U && program.instance_defaults.size() == 1U
            && program.material.bindings.empty() && program.material.program.find("instance uniform") != std::string::npos,
            "the Colorization register is a per-instance uniform, not a shared material uniform");
        auto values = material::make_instance(program);
        check(bool(material::update(program, {}, values)), "no team colour: the effect's declared default stays");
        const auto* standing = std::get_if<assets::Vec4f>(&values.parameters[0U].value);
        check(standing && standing->x == 1.0F && standing->w == 4.0F, "the default is the effect's own, not an invented colour");
        const std::array colour_words{std::bit_cast<std::uint32_t>(0.25F), std::bit_cast<std::uint32_t>(0.5F),
            std::bit_cast<std::uint32_t>(0.75F), std::bit_cast<std::uint32_t>(1.0F)};
        const std::array colour{presentation::shader_evaluation::ParameterInput{*program.colorization,
            {assets::EffectValueKind::floating, colour_words}}};
        check(bool(material::update(program, {colour, {}}, values)), "a team colour parameter override updates");
        const auto* tinted = std::get_if<assets::Vec4f>(&values.parameters[0U].value);
        check(tinted && tinted->x == 0.25F && tinted->y == 0.5F && tinted->z == 0.75F && tinted->w == 1.0F,
            "the override reaches the per-instance Colorization register");
    }
    check(numeric_program && !numeric_program.value().colorization, "a program without Colorization has no team colour input");
    Fixture engine; engine.numeric(true);
    Fixture absent_layout; absent_layout.numeric(false);
    const auto explicit_layout = absent_layout.vertex.glsl;
    absent_layout.vertex.glsl.erase(absent_layout.vertex.glsl.find("binding=0,set=0,"), 16U);
    check(bool(absent_layout.assemble()), "typed reflected bank identity remains authoritative without optional GLSL qualifiers");
    absent_layout.vertex.glsl = explicit_layout;
    absent_layout.vertex.glsl.replace(absent_layout.vertex.glsl.find("binding=0"), 9U, "binding=1");
    check(!absent_layout.assemble(), "an explicitly conflicting GLSL binding still refuses");
    const auto engine_program = engine.assemble();
    check(bool(engine_program), "scene input gets a qualified numeric update plan");
    check(engine_program && engine_program.value().parameters.empty(),
        "engine-owned inputs cannot acquire authored numeric overrides");
    if (engine_program) {
        auto values = material::make_instance(engine_program.value());
        check(!material::update(engine_program.value(), {}, values) && !values.valid,
            "missing current engine input cannot freeze the effect's default");
        const std::array words{std::bit_cast<std::uint32_t>(5.0F)};
        const std::array inputs{presentation::shader_evaluation::EngineInput{
            presentation::shader_bindings::EngineInput::time, {assets::EffectValueKind::floating, words}}};
        check(bool(material::update(engine_program.value(), {{}, inputs}, values)) && values.valid,
            "current scene input updates the preallocated instance-register values");
        check(engine_program.value().material.program.find("instance uniform") == std::string::npos
            && values.parameters.empty() && values.material.bindings.size() == 1U,
            "scene registers remain shared material uniforms with required current providers");
    }
    Fixture object; object.numeric(true, true);
    const auto object_program = object.assemble();
    check(object_program && object_program.value().instance_defaults.size() == 1U
        && object_program.value().material.bindings.empty()
        && object_program.value().material.program.find("instance uniform") != std::string::npos,
        "object registers have independent per-instance uniforms");
    Fixture sampled; sampled.sampler();
    const auto sampled_program = sampled.assemble();
    check(bool(sampled_program), "typed sampler/texture relationships and default sampling policy assemble");
    if (!sampled_program) std::cerr << sampled_program.error().message << '\n';
    if (sampled_program) check(sampled_program.value().textures.size() == 1U
        && sampled_program.value().textures[0U].parameter == "Image" && sampled_program.value().textures[0U].default_name == "invented"
        && sampled_program.value().material.program.find("filter_nearest, repeat_enable") != std::string::npos,
        "sampler binding follows its actual texture parameter and normalized state");
    { // ANISOTROPIC min/mag/mip (as retail effects declare with MaxAnisotropy 16) is the viewer's anisotropic sampling.
        Fixture aniso; aniso.sampler();
        std::deque<std::vector<std::byte>> words;
        const auto add = [&](std::uint32_t id, std::uint32_t word) {
            assets::EffectType type; type.kind = assets::EffectValueKind::integer; type.value_class = assets::EffectValueCategory::row_matrix;
            type.rows = type.columns = 1U;
            auto& data = words.emplace_back();
            for (unsigned i = 0U; i < 4U; ++i) data.push_back(static_cast<std::byte>((word >> (8U * i)) & 255U));
            assets::EffectValue item; item.type = aniso.effect.types.size(); item.bytes = data;
            aniso.effect.types.push_back(type); aniso.effect.values.push_back(item);
            aniso.effect.states.push_back({id, 256U, aniso.effect.values.size() - 1U, {}, 0U});
            aniso.effect.values[0U].sampler_elements[0U].states.push_back(aniso.effect.states.size() - 1U);
        };
        add(170U, 3U); add(169U, 3U); add(171U, 3U); add(174U, 16U);
        const auto program = aniso.assemble();
        check(program && program.value().material.program.find("filter_linear_mipmap_anisotropic, repeat_enable") != std::string::npos,
            "an anisotropic sampler maps to the viewer's anisotropic sampling");
        if (!program) std::cerr << program.error().message << '\n';
    }
    // The shape the stock bump-colorize, additive-2x and sky-dome effects declare (minification and mip anisotropic,
    // magnification linear) is the same anisotropic sampling; point magnification stays refused.
    for (const std::uint32_t magnification : {2U, 1U}) {
        Fixture variant; variant.sampler();
        std::deque<std::vector<std::byte>> words;
        const auto add = [&](std::uint32_t id, std::uint32_t word) {
            assets::EffectType type; type.kind = assets::EffectValueKind::integer; type.value_class = assets::EffectValueCategory::row_matrix;
            type.rows = type.columns = 1U;
            auto& data = words.emplace_back();
            for (unsigned i = 0U; i < 4U; ++i) data.push_back(static_cast<std::byte>((word >> (8U * i)) & 255U));
            assets::EffectValue item; item.type = variant.effect.types.size(); item.bytes = data;
            variant.effect.types.push_back(type); variant.effect.values.push_back(item);
            variant.effect.states.push_back({id, 256U, variant.effect.values.size() - 1U, {}, 0U});
            variant.effect.values[0U].sampler_elements[0U].states.push_back(variant.effect.states.size() - 1U);
        };
        add(170U, 3U); add(169U, magnification); add(171U, 3U); add(174U, 16U);
        const auto program = variant.assemble();
        if (magnification == 2U)
            check(program && program.value().material.program.find("filter_linear_mipmap_anisotropic, repeat_enable") != std::string::npos,
                "anisotropic minification with linear magnification is the viewer's anisotropic sampling");
        else check(!program, "anisotropic minification with point magnification still refuses");
    }
    sampled.fragment.reflection.combined_samplers.clear();
    check(!sampled.assemble(), "unassociated combined sampler refuses");
    Fixture unbound; unbound.sampler(); unbound.effect.values[1U].object_slots[0U] = 0U;
    unbound.effect.source.logical_path = "data/art/shaders/invented.fxo";
    const auto missing_texture = unbound.assemble();
    check(missing_texture && missing_texture.value().textures.size() == 1U && missing_texture.value().textures[0U].parameter == "Image"
        && missing_texture.value().textures[0U].default_name.empty(),
        "a texture without an effect default is supplied by its material parameter at draw, not refused at admission");
    unbound.effect.types[1U].semantic = "FOW_TEXTURE";
    const auto engine_texture = unbound.assemble();
    check(engine_texture && engine_texture.value().textures[0U].engine == presentation::shader_bindings::EngineInput::fog_texture,
        "engine texture identity remains an explicit required provider independent of its empty default");
    // S-37: a vertex stage that writes a FOG output feeds the fixed-function blend toward the stored fog colour.
    const auto with_fog_output = [](std::uint32_t usage) {
        Fixture fixture;
        fixture.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; layout(location=1) out float fogf;"
            " void main(){gl_Position=p; uv=p.xy; fogf=0.5;}";
        runtime::ReflectedType scalar; scalar.scalar = runtime::ScalarKind::floating; scalar.bit_width = 32U; scalar.vector_width = 1U;
        fixture.vertex.reflection.types.push_back(scalar);
        runtime::ReflectedInterface fog; fog.direction = runtime::InterfaceDirection::output;
        fog.emitted_name = "fogf"; fog.location = 1U; fog.type = static_cast<std::uint32_t>(fixture.vertex.reflection.types.size() - 1U);
        fog.source.availability = runtime::AssociationAvailability::public_backend_metadata;
        fog.source.semantic = runtime::D3dSemanticIdentity{usage, 0U, usage == 11U ? "FOG" : "TEXCOORD"};
        fixture.vertex.reflection.interfaces.push_back(fog);
        return fixture.assemble();
    };
    const auto fogged = with_fog_output(11U);
    check(fogged && fogged.value().fogged
        && fogged.value().material.program.find("eawr_fog_factor = clamp(eawr_va") != std::string::npos
        && fogged.value().material.program.find(".x, 0.0, 1.0);") == std::string::npos
        && fogged.value().material.program.find("ALBEDO = mix(eawr_distance_fog_color, ALBEDO, mix(1.0, eawr_fog_factor, eawr_distance_fog_enabled));") != std::string::npos
        && fogged.value().material.program.find("global uniform vec3 eawr_distance_fog_color;") != std::string::npos
        && fogged.value().material.program.find("global uniform float eawr_distance_fog_enabled;") != std::string::npos,
        "a FOG output blends the final stored colour toward the stored fog colour by the vertex stage's factor, and only while the scene's fog is on (S-37, R-FOG-01)");
    const auto unfogged = with_fog_output(5U);
    check(unfogged && !unfogged.value().fogged && unfogged.value().material.program.find("eawr_fog_factor") == std::string::npos,
        "a stage without a FOG output draws no fog blend");
    Fixture plain;
    const auto plain_program = plain.assemble();
    check(plain_program && !plain_program.value().fogged && plain_program.value().material.program.find("eawr_distance_fog_color") == std::string::npos,
        "a stage without any fog output declares no fog uniform");
}
} // namespace
int main() { contracts(); return checks.finish(); }
