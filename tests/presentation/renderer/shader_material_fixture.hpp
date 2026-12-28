#pragma once

#include "eawr/presentation/shader_material.hpp"
#include <bit>

// In-memory reflected stages used by both the CPU contracts and the linked renderer probe.
namespace shader_fixture {
namespace assets = eawr::assets;
namespace presentation = eawr::presentation;
namespace runtime = presentation::shader_runtime;
namespace material = presentation::shader_material;

struct Fixture {
    assets::EffectView effect;
    runtime::StageArtifact vertex, fragment;
    presentation::shader_techniques::PassBoundary pass;
    std::vector<std::byte> defaults, vectors;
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
    void transform_bank(assets::EffectValueCategory layout) {
        numeric(true, true);
        defaults.resize(64U);
        effect.values.front().bytes = defaults;
        auto& transform = effect.types.front();
        transform.semantic = "WORLDVIEWPROJECTION";
        transform.value_class = layout;
        transform.rows = 4U;
        auto& stage = effect.programs.front();
        stage.constant_types.front().value_class = static_cast<std::uint16_t>(layout);
        stage.constant_types.front().rows = 4U;
        stage.constants.front().register_count = 4U;
    }
    void hull(bool column_eye = false) {
        transform_bank(assets::EffectValueCategory::column_matrix);
        auto& stage = effect.programs.front();
        for (const auto name : {"EYE_OBJ_POSITION", "DIR_LIGHT_OBJ_VEC_0"}) {
            const auto index = effect.types.size();
            auto type = effect.types.front();
            type.semantic = type.name = name;
            type.value_class = column_eye && index == 1U ? assets::EffectValueCategory::column_matrix
                : assets::EffectValueCategory::vector;
            type.rows = 1U;
            effect.types.push_back(type);
            auto value = effect.values.front();
            value.type = index;
            value.bytes = value.bytes.first(16U);
            effect.values.push_back(value);
            effect.parameters.push_back({index, 0U, {}});
            auto reflected = stage.constant_types.front();
            reflected.value_class = static_cast<std::uint16_t>(type.value_class);
            reflected.rows = 1U;
            stage.constant_types.push_back(reflected);
            auto constant = stage.constants.front();
            constant.name = name;
            constant.type = index;
            constant.parameter = index;
            constant.register_index = index == 1U ? 4U : (column_eye ? 8U : 5U);
            constant.register_count = column_eye && index == 1U ? 4U : 1U;
            stage.constants.push_back(constant);
        }
        vertex.reflection.types.back().array_dimensions.front().literal_count = column_eye ? 9U : 6U;
        vertex.glsl = std::string("layout(binding=0,set=0,std140) uniform Constants {vec4 rows[")
            + (column_eye ? "9" : "6") + "];} bank;"
            "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){"
            "gl_Position=vec4(dot(p,bank.rows[0]),dot(p,bank.rows[1]),dot(p,bank.rows[2]),dot(p,bank.rows[3]));"
            + (column_eye ? "uv=vec2(0.65+bank.rows[5].x*0.001,0.5+bank.rows[8].x*0.4);}"
                          : "uv=vec2(0.65+bank.rows[4].x*0.001,0.5+bank.rows[5].x*0.4);}");
        fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.05,1.0);}";
    }
    auto assemble(material::Limits limits = {}) const { return material::assemble(effect, vertex, fragment, pass, limits); }
};
} // namespace shader_fixture
