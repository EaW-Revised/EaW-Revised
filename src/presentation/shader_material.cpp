#include "eawr/presentation/shader_material.hpp"
#include "shader_diagnostic.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <variant>

namespace eawr::presentation::shader_material {
namespace {
namespace lower = shader_lowering;
namespace runtime = shader_runtime;
using core::Result;
struct Failure final { std::string message; std::string_view code{diagnostic_codes::interface_mismatch}; };
void require(bool condition, std::string_view message, std::string_view code = diagnostic_codes::interface_mismatch) {
    if (!condition) throw Failure{std::string(message), code};
}
std::string type_name(lower::Type type) {
    if (type.scalar == lower::Scalar::sampler_2d) return "sampler2D";
    if (type.width == 1U) {
        switch (type.scalar) {
        case lower::Scalar::floating: return "float";
        case lower::Scalar::signed_integer: return "int";
        case lower::Scalar::unsigned_integer: return "uint";
        case lower::Scalar::boolean: return "bool";
        case lower::Scalar::sampler_2d: break;
        }
    }
    const auto prefix = type.scalar == lower::Scalar::floating ? "vec"
        : type.scalar == lower::Scalar::signed_integer ? "ivec"
        : type.scalar == lower::Scalar::unsigned_integer ? "uvec" : "bvec";
    return prefix + std::to_string(type.width);
}
std::size_t plan_bytes(const shader_evaluation::Plan& plan) {
    std::size_t bytes = sizeof(plan) + plan.source.logical_path.capacity() + plan.source.source_id.capacity()
        + plan.source.layer_id.capacity() + plan.uniforms.capacity() * sizeof(shader_evaluation::Uniform)
        + plan.states.capacity() * sizeof(shader_evaluation::State);
    const auto operand_bytes = [](const shader_evaluation::Operand& operand) {
        return operand.parameters.capacity() * sizeof(shader_evaluation::ParameterDependency)
            + operand.defaults.capacity() * sizeof(std::uint32_t);
    };
    for (const auto& uniform : plan.uniforms) bytes += uniform.binding.name.capacity()
        + uniform.binding.default_words.capacity() * sizeof(std::uint32_t) + operand_bytes(uniform.operand);
    for (const auto& state : plan.states) bytes += operand_bytes(state.operand);
    return bytes;
}
std::size_t program_bytes(const Program& program) {
    std::size_t bytes = sizeof(program) + program.material.program.capacity() + program.material.technique.capacity()
        + program.material.pass_name.capacity() + program.blend_on_program.capacity() + plan_bytes(program.vertex.updates) + plan_bytes(program.fragment.updates)
        + (program.vertex.uniforms.capacity() + program.fragment.uniforms.capacity()) * sizeof(Uniform)
        + program.textures.capacity() * sizeof(Texture) + program.parameters.capacity() * sizeof(ParameterRecipe);
    for (const auto& parameter : program.parameters) bytes += parameter.name.capacity();
    for (const auto* values : {&program.material.bindings, &program.instance_defaults}) {
        bytes += values->capacity() * sizeof(MaterialBinding);
        for (const auto& binding : *values) {
            bytes += binding.name.capacity();
            if (const auto* text = std::get_if<std::string>(&binding.value)) bytes += text->capacity();
        }
    }
    for (const auto* stage : {&program.vertex, &program.fragment})
        for (const auto& uniform : stage->uniforms) bytes += uniform.name.capacity();
    for (const auto& texture : program.textures)
        bytes += texture.uniform.capacity() + texture.parameter.capacity() + texture.default_name.capacity();
    return bytes;
}
lower::Type reflected_type(const runtime::StageReflection& reflection, runtime::TypeIndex index) {
    require(index < reflection.types.size(), "reflected type index is invalid");
    const auto& type = reflection.types[index];
    require(type.kind == runtime::TypeKind::scalar_vector_matrix && type.scalar.has_value()
        && type.columns == 1U && type.array_dimensions.empty() && type.bit_width == 32U,
        "unsupported reflected interface type");
    lower::Scalar scalar{};
    switch (*type.scalar) {
    case runtime::ScalarKind::floating: scalar = lower::Scalar::floating; break;
    case runtime::ScalarKind::signed_integer: scalar = lower::Scalar::signed_integer; break;
    case runtime::ScalarKind::unsigned_integer: scalar = lower::Scalar::unsigned_integer; break;
    case runtime::ScalarKind::boolean: scalar = lower::Scalar::boolean; break;
    }
    return {scalar, type.vector_width};
}
const runtime::ReflectedInterface& interface_port(const runtime::StageArtifact& artifact, const lower::Port& port) {
    const runtime::ReflectedInterface* found{};
    for (const auto& item : artifact.reflection.interfaces) {
        if ((item.direction == runtime::InterfaceDirection::input) != (port.direction == lower::Direction::input)) continue;
        if (item.emitted_name != port.source_name) continue;
        // The vkd3d GLSL leaves varyings without layout qualifiers; the reflected signature carries their location.
        if (port.layout.location && (item.location != port.layout.location
            || item.component.value_or(0U) != port.layout.component.value_or(0U))) continue;
        require(!found, "ambiguous reflected stage port"); found = &item;
    }
    require(found != nullptr, "stage port has no exact reflected association");
    require(!found->builtin && !found->sample && !found->index.value_or(0U)
        && reflected_type(artifact.reflection, found->type) == port.type,
        "reflected stage port disagrees with lowered port");
    const auto interpolation = found->interpolation == runtime::Interpolation::flat ? lower::Interpolation::flat
        : found->interpolation == runtime::Interpolation::smooth ? lower::Interpolation::smooth : lower::Interpolation::no_perspective;
    require(interpolation == port.interpolation && found->centroid == port.centroid, "interpolation disagrees with reflection");
    return *found;
}
std::string vertex_input(const runtime::ReflectedInterface& item, const lower::Port& port, std::uint32_t& semantics) {
    const auto type = port.type;
    require(item.source.availability == runtime::AssociationAvailability::public_backend_metadata
        && item.source.semantic.has_value(), "vertex input lacks a qualified source semantic association", diagnostic_codes::semantic);
    const auto& semantic = *item.source.semantic;
    if (port.read_mask && semantic.usage < 16U && semantic.index < 2U) semantics |= vertex_semantic_bit(semantic.usage, semantic.index);
    require(semantic.index == 0U || (semantic.usage == 5U && semantic.index == 1U), "unsupported vertex semantic index", diagnostic_codes::semantic);
    require(type.scalar == lower::Scalar::floating, "unsupported vertex input scalar");
    const auto vector = [&](const std::string& value, std::uint32_t components) {
        require((port.read_mask & ~((1U << components) - 1U)) == 0U, "vertex attribute reads unavailable components");
        if (type.width == 1U) return "(" + value + ").x";
        if (type.width == 2U) return "(" + value + ").xy";
        if (type.width == components) return value;
        if (type.width == 3U && components == 2U) return "vec3(" + value + ", 0.0)";
        require(type.width == 4U, "unsupported vertex attribute width");
        return "vec4(" + value + (components == 2U ? ", 0.0, 0.0)" : ", 0.0)");
    };
    switch (semantic.usage) {
    case 0U:
        if (type.width == 4U) return "vec4(VERTEX.x, -VERTEX.z, VERTEX.y, 1.0)";
        return vector("eawr_asset_vector(VERTEX)", 3U);
    case 3U:
        return vector("eawr_asset_vector(NORMAL)", 3U);
    case 5U:
        return vector(semantic.index ? "UV2" : "UV", 2U);
    case 6U:
        return vector("eawr_asset_vector(TANGENT)", 3U);
    case 7U:
        return vector("eawr_asset_vector(CUSTOM0.x * TANGENT + CUSTOM0.y * NORMAL + CUSTOM0.z * cross(NORMAL, TANGENT))", 3U);
    case 10U:
        require(type.width == 4U, "color input must be float4"); return "COLOR";
    default: throw Failure{"unsupported vertex input semantic", diagnostic_codes::semantic};
    }
}
using LinkKey = std::pair<std::uint32_t, std::uint32_t>; // location (or semantic), component
constexpr std::uint32_t semantic_link_base = 0x1000U; // above every register location
LinkKey link_key(const runtime::StageArtifact& artifact, const lower::Port& port) {
    if (port.layout.location) return {*port.layout.location, port.layout.component.value_or(0U)};
    const auto& item = interface_port(artifact, port);
    // Direct3D 9 pairs a pixel input with a vertex output by semantic (usage and index), never by register number: a shader
    // model 3 pair numbers the two stages' interpolators independently (the planet effect's highest-detail technique).
    if (item.source.availability == runtime::AssociationAvailability::public_backend_metadata && item.source.semantic)
        return {semantic_link_base + item.source.semantic->usage * 256U + item.source.semantic->index, item.component.value_or(0U)};
    require(item.location.has_value(), "varying has neither a layout location nor a reflected location");
    return {*item.location, item.component.value_or(0U)};
}
using LinkWidths = std::map<LinkKey, std::uint32_t>; // widest side of each linked varying
std::string depth_expression(bool compatibility) {
    const auto policy = clip_depth_transform(compatibility);
    return "(" + std::to_string(policy.w_scale) + ".0 * POSITION.w + "
        + std::to_string(policy.z_scale) + ".0 * POSITION.z)";
}
// The translated vertex stage computes its clip position from the scene camera's matrices, so the same code run by a shadow pass
// (Godot renders the sun's shadow map through the material's own vertex stage with the light's matrices) would write the scene
// camera's position into the shadow map and the surface would cast no shadow. The sun's shadow projection is orthographic
// (its w row is zero) while the translated scene camera is perspective, and that pass takes the engine's own transform of the
// undeformed vertex: the shadow is the mesh's rest silhouette.
inline constexpr std::string_view shadow_position_guard =
    "    if (abs(PROJECTION_MATRIX[2][3]) < 0.5) {\n"
    "        POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0);\n";
std::string varying(const runtime::StageArtifact& artifact, const lower::Port& port) {
    require(port.interpolation != lower::Interpolation::no_perspective && !port.centroid,
        "unsupported varying layout or interpolation");
    const auto key = link_key(artifact, port);
    return "eawr_link_" + std::to_string(key.first) + (key.second ? "_" + std::to_string(key.second) : std::string{});
}
// A varying is declared as wide as the wider of its two sides; the narrower side pads or truncates. D3D reads only components
// the other stage wrote (link() refuses otherwise), so the pad value is never observed.
std::string varying_type(const lower::Port& port, std::uint32_t width) {
    return type_name({port.type.scalar, width});
}
std::string padded(const std::string& value, std::uint32_t from, std::uint32_t to, const lower::Port& port) {
    if (from == to) return value;
    std::string out = type_name({port.type.scalar, to}) + "(" + value;
    for (std::uint32_t i = from; i < to; ++i) out += ", 0.0";
    return out + ")";
}
std::string truncated(const std::string& value, std::uint32_t from, std::uint32_t to) {
    return from == to ? value : value + "." + std::string("xyzw").substr(0U, to);
}
// What the translated material realizes of an effect's render state. A pass outside this set is still refused (state code).
struct RenderVariant final {
    enum class Blend { none, mix, add, multiply } blend{Blend::none};
    bool alpha_one{};   // the stage's alpha plays no part (blend_add and blend_mul must see alpha 1)
    bool depth_write{true};
    shader_states::Cull cull{shader_states::Cull::counter_clockwise};
    std::optional<std::pair<shader_states::Compare, std::uint32_t>> alpha_test; // compare and reference (0..255)
    [[nodiscard]] bool writes_alpha() const noexcept { return blend != Blend::none || alpha_test.has_value(); }
    [[nodiscard]] RenderPass pass() const noexcept {
        return blend != Blend::none ? RenderPass::transparent : alpha_test ? RenderPass::alpha_tested : RenderPass::opaque;
    }
};
// Blending chosen by a parameter or an effect expression (a bool or int effect parameter, or an expression of engine inputs,
// assigned to AlphaBlendEnable): the one dynamic state
// with a translated pair of variants. The returned index is the position among the pass's evaluated state assignments.
std::optional<std::size_t> blend_choice_state(const shader_techniques::PassBoundary& pass) {
    for (const auto& state : pass.render_state) {
        if (state.field != shader_states::Field::blend_enabled || !state.assigned || state.assigned->literal
            || (!state.assigned->parameter && !state.assigned->expression)) continue;
        // Duplicate assignments are retained in file order; the last one is the effective state.
        for (std::size_t i = pass.assignments.assignments.size(); i-- > 0U;) {
            const auto& item = pass.assignments.assignments[i];
            if (item.field != shader_states::Field::blend_enabled) continue;
            if (item.state == state.assigned->state && !item.literal) return i;
            break;
        }
    }
    return {};
}
// blend_override: realize a blend_enabled that a parameter sets as this fixed choice (one of the two variants).
// What a dynamic state is assigned from, as fixed text for refusal evidence: the parameter or expression identity and, for an
// expression, its input constant names. Never shader source.
std::string dynamic_source(const assets::EffectView* effect, const shader_techniques::EffectiveState& state) {
    if (!state.assigned) return "[unassigned]";
    const auto& assigned = *state.assigned;
    std::string text = std::string("[kind=") + std::to_string(static_cast<int>(assigned.source_kind));
    if (assigned.parameter) text += ",parameter=" + std::to_string(*assigned.parameter);
    if (assigned.expression) {
        text += ",expression=" + std::to_string(*assigned.expression);
        if (effect && *assigned.expression < effect->expressions.size()) {
            const auto& expression = effect->expressions[*assigned.expression];
            text += ",bytes=" + std::to_string(expression.bytes.size()) + ",inputs=";
            for (std::size_t i = 0; i < expression.inputs.size(); ++i) text += (i ? "|" : "") + std::string(expression.inputs[i].name);
        }
    }
    return text + "]";
}
RenderVariant qualify_states(const shader_techniques::PassBoundary& pass, std::optional<bool> blend_override = {},
    const assets::EffectView* effect = nullptr) {
    using shader_states::Field;
    require(!pass.cleanup, "cleanup cannot be admitted as a geometry pass", diagnostic_codes::state);
    const auto defaults = shader_states::render_defaults(true);
    require(pass.render_state.size() == defaults.size(), "effective render state is incomplete", diagnostic_codes::state);
    // Messages are fixed text plus field names and values, never shader source; "~dyn" marks a state a parameter or
    // expression sets, which no variant covers.
    std::map<Field, shader_states::Literal> value;
    std::string dynamic;
    std::set<Field> fields;
    for (const auto& state : pass.render_state) {
        const auto baseline = std::find_if(defaults.begin(), defaults.end(), [&](const auto& item) { return item.field == state.field; });
        require(baseline != defaults.end() && fields.insert(state.field).second, "unknown or duplicate render state", diagnostic_codes::state);
        const auto& current = state.assigned ? state.assigned->literal : state.initial;
        if (!current && state.field == Field::blend_enabled && blend_override) { value.emplace(state.field, *blend_override); continue; }
        if (!current) { dynamic += (dynamic.empty() ? "" : ",") + std::string(shader_states::field_name(state.field)) + "~dyn" + dynamic_source(effect, state); continue; }
        value.emplace(state.field, *current);
    }
    require(dynamic.empty() && (blend_override || !pass.assignments.requires_evaluation), "effective render state is dynamic: " + dynamic, diagnostic_codes::state);
    const auto baseline_of = [&](const Field field) {
        return std::find_if(defaults.begin(), defaults.end(), [&](const auto& item) { return item.field == field; })->literal;
    };
    const auto text = [&](const Field field) { return std::string(shader_states::field_name(field)) + "=" + shader_states::literal_text(value.at(field)); };
    // Every field outside the realized set must stay at its baseline.
    constexpr std::array realized{Field::depth_write, Field::cull, Field::alpha_test, Field::alpha_compare, Field::alpha_reference,
        Field::blend_enabled, Field::blend_source, Field::blend_destination, Field::blend_operation, Field::separate_alpha,
        Field::alpha_source, Field::alpha_destination, Field::alpha_operation};
    std::string refused;
    for (const auto& [field, literal] : value) {
        if (std::ranges::find(realized, field) != realized.end() || literal == baseline_of(field)) continue;
        refused += (refused.empty() ? "" : ",") + text(field);
    }
    require(refused.empty(), "render state has no translated variant: " + refused, diagnostic_codes::state);
    using shader_states::BlendFactor;
    RenderVariant variant;
    variant.depth_write = std::get<bool>(value.at(Field::depth_write));
    variant.cull = std::get<shader_states::Cull>(value.at(Field::cull));
    if (std::get<bool>(value.at(Field::alpha_test))) {
        const auto* reference = std::get_if<std::uint32_t>(&value.at(Field::alpha_reference));
        require(reference != nullptr && *reference <= 255U, "alpha test reference is not an 8-bit value", diagnostic_codes::state);
        variant.alpha_test = std::pair{std::get<shader_states::Compare>(value.at(Field::alpha_compare)), *reference};
    }
    if (std::get<bool>(value.at(Field::blend_enabled))) {
        // Blend factors and operations matter only while blending is on.
        const auto source = std::get<BlendFactor>(value.at(Field::blend_source));
        const auto destination = std::get<BlendFactor>(value.at(Field::blend_destination));
        const bool alpha_over = source == BlendFactor::source_alpha && destination == BlendFactor::inverse_source_alpha;
        const bool alpha_add = source == BlendFactor::source_alpha && destination == BlendFactor::one;
        const bool one_add = source == BlendFactor::one && destination == BlendFactor::one;
        // The Direct3D 9 blend equation is source * sourceFactor + destination * destinationFactor, per colour channel. The
        // pairs below reduce to a plain destination * source product, which is Godot's blend_mul with the source colour as
        // ALBEDO and alpha 1: ZERO + SRCCOLOR (destination * source) and DESTCOLOR + ZERO (source * destination). The
        // source colour is saturated first (the original's 8-bit target clamps it), so the product stays inside 0..1 as there.
        // DESTCOLOR + SRCCOLOR is twice the product, clamped at one by the original's target; the float scene buffer would
        // keep the excess for later draws, so that pair has no variant.
        const bool product = (source == BlendFactor::zero && destination == BlendFactor::source_color)
            || (source == BlendFactor::destination_color && destination == BlendFactor::zero);
        require(std::get<shader_states::BlendOperation>(value.at(Field::blend_operation)) == shader_states::BlendOperation::add
                && !std::get<bool>(value.at(Field::separate_alpha)) && (alpha_over || alpha_add || one_add || product),
            "blend state has no translated variant: " + text(Field::blend_source) + "," + text(Field::blend_destination) + ","
                + text(Field::blend_operation) + "," + text(Field::separate_alpha), diagnostic_codes::state);
        variant.blend = product ? RenderVariant::Blend::multiply : alpha_over ? RenderVariant::Blend::mix : RenderVariant::Blend::add;
        variant.alpha_one = one_add || product;
    }
    return variant;
}
std::string render_mode(const RenderVariant& variant) {
    using shader_states::Cull;
    std::string mode = "unshaded";
    if (variant.blend != RenderVariant::Blend::none) {
        mode += variant.blend == RenderVariant::Blend::add ? ", blend_add" : variant.blend == RenderVariant::Blend::multiply ? ", blend_mul" : ", blend_mix";
    }
    // Godot draws depth for opaque materials only by default; a blended one needs an explicit choice either way.
    if (!variant.depth_write) mode += ", depth_draw_never";
    else if (variant.pass() == RenderPass::transparent) mode += ", depth_draw_always";
    // The mesh upload swaps winding for the hand adapters' Godot back culling, which is the source's baseline
    // counter-clockwise culling (the retail default keeps the faces that wind clockwise): the translated materials draw the
    // same uploaded meshes, so counter-clockwise culling is Godot back culling and source clockwise culling is front
    // culling. The opposite mapping drew a hull inside-out and dropped a planet entirely (rig capture, legacy #3824).
    mode += variant.cull == Cull::none ? ", cull_disabled" : variant.cull == Cull::clockwise ? ", cull_front" : ", cull_back";
    return mode + ", skip_vertex_transform";
}
// The fragment tail after ALBEDO: alpha for a blended or tested pass, and the alpha test itself.
std::string alpha_epilogue(const RenderVariant& variant, const std::string& local) {
    std::string out;
    if (variant.blend != RenderVariant::Blend::none && variant.alpha_one) out += "    ALPHA = 1.0;\n";
    else if (variant.writes_alpha()) out += "    ALPHA = " + local + ".a;\n";
    // Writing a scissor threshold keeps an opaque alpha-tested material in Godot's opaque pass (colour and depth for the
    // survivors); the exact D3D comparison below is the discard, so the threshold itself rejects nothing.
    if (variant.alpha_test && variant.blend == RenderVariant::Blend::none) out += "    ALPHA_SCISSOR_THRESHOLD = 0.0;\n";
    if (variant.alpha_test) {
        const auto [compare, reference] = *variant.alpha_test;
        constexpr std::array<std::string_view, 8U> operators{"false", "<", "==", "<=", ">", "!=", ">=", "true"};
        const auto index = static_cast<std::size_t>(compare) - 1U;
        const std::string_view op = index < operators.size() ? operators[index] : "false";
        const std::string test = op == "false" || op == "true" ? std::string(op)
            : local + ".a " + std::string(op) + " " + std::to_string(reference) + ".0 / 255.0";
        out += "    if (!(" + test + ")) discard;\n";
    }
    return out;
}
// The fixed-function fog blend of a stage that writes the FOG output (S-37): the vertex stage's factor travels in its own
// varying and the fragment stage blends its final stored colour toward the environment's stored fog colour by it. Only an
// opaque or alpha-mixed pass is blended; an additive or multiplied pass keeps its colour (the installed additive effects
// write a constant factor, S-37).
// `eawr_distance_fog_enabled` is 1 while the environment's fog-enable byte is set (R-FOG-01), else 0, and the blend factor is
// forced to 1 (no blend) without it: the generic D3D9 rule with the device fog state off; that the engine turns that state
// off with the environment's fog is unverified (G-FOG-01, S-37). A computed factor is already 1 with fog off, but an
// effect that writes a constant factor other than 1 (the solid-colour effect writes 0) would otherwise draw the fog colour.
inline constexpr std::string_view fog_factor_varying = "eawr_fog_factor", fog_color_uniform = "eawr_distance_fog_color",
    fog_enabled_uniform = "eawr_distance_fog_enabled";
inline constexpr std::uint32_t usage_fog = 11U;
bool fog_blends(const RenderVariant& variant) noexcept {
    return variant.blend == RenderVariant::Blend::none || variant.blend == RenderVariant::Blend::mix;
}
// `fogged` is written by the vertex stage (it writes a FOG output) and read by the fragment stage of the same material.
void reconcile_ports(const runtime::StageArtifact& artifact, const lower::LoweredStage& stage,
    std::string& declarations, std::string& body, bool vertex, std::uint32_t& semantics, const RenderVariant& variant,
    const LinkWidths& widths, bool& fogged) {
    std::string arguments;
    bool position{}, color{};
    std::set<std::tuple<lower::Direction, std::optional<std::uint32_t>, std::uint32_t>> locations;
    std::size_t index{};
    for (const auto& port : stage.ports) {
        const bool input = port.direction == lower::Direction::input;
        const auto local = std::string(vertex ? "eawr_va" : "eawr_fa") + std::to_string(index++);
        if (!arguments.empty()) arguments += ", ";
        arguments += local;
        body += "    " + type_name(port.type) + " " + local;
        if (port.builtin == lower::Builtin::none) {
            const auto& reflected = interface_port(artifact, port);
            const bool varying_port = vertex ? port.direction == lower::Direction::output : port.direction == lower::Direction::input;
            const auto key = varying_port ? link_key(artifact, port)
                : LinkKey{port.layout.location.value_or(0U), port.layout.component.value_or(0U)};
            require(locations.emplace(port.direction, std::optional<std::uint32_t>(key.first), key.second).second,
                "duplicate stage port location");
            if (vertex && input) body += " = " + vertex_input(reflected, port, semantics);
            else if (vertex || input) {
                const auto name = varying(artifact, port);
                const auto found = widths.find(link_key(artifact, port));
                const auto width = found != widths.end() ? found->second : port.type.width;
                if (vertex) declarations += std::string(port.interpolation == lower::Interpolation::flat ? "varying flat " : "varying ")
                    + varying_type(port, width) + " " + name + ";\n";
                if (input) body += " = " + truncated(name, width, port.type.width);
            } else {
                require(port.layout.location == 0U && port.type == lower::Type{lower::Scalar::floating, 4U}
                    && port.written_mask == 15U && !color, "unsupported fragment output");
                // An opaque pass (no blending, no alpha test) leaves its output alpha in the render target's alpha channel, which
                // nothing realized here reads: the translated blends use source alpha only and the back buffer is presented
                // without alpha. A blended or tested pass writes the stage alpha (alpha_epilogue).
                color = true;
            }
        } else {
            // The pinned producer initializes this vertex builtin even for
            // triangle stages. Admit only its typed, unread, proven-one value.
            const bool point_size = vertex && !input && port.builtin == lower::Builtin::point_size
                && port.type == lower::Type{lower::Scalar::floating, 1U} && port.read_mask == 0U
                && port.written_mask == 1U && port.proven_one_mask == 1U;
            if (!point_size && !(vertex && !input && port.builtin == lower::Builtin::position
                && port.type == lower::Type{lower::Scalar::floating, 4U} && port.written_mask == 15U && !position)) {
                std::string issue = "unsupported builtin port builtin=" + port.source_name
                    + " stage=" + (vertex ? "vertex" : "fragment") + " direction=" + (input ? "input" : "output")
                    + " type=" + type_name(port.type) + " read=" + std::to_string(port.read_mask)
                    + " written=" + std::to_string(port.written_mask) + " one=" + std::to_string(port.proven_one_mask);
                bool public_builtin{}, semantic{};
                for (const auto& reflected : artifact.reflection.interfaces) {
                    if (!reflected.builtin || reflected.emitted_name != port.source_name) continue;
                    public_builtin = true;
                    issue += " public_builtin=" + std::to_string(reflected.builtin->spirv_identity);
                    if (reflected.source.semantic) {
                        semantic = true;
                        issue += " usage=" + std::to_string(reflected.source.semantic->usage)
                            + " semantic_index=" + std::to_string(reflected.source.semantic->index);
                    }
                }
                if (!public_builtin) issue += " public_builtin=unavailable";
                if (!semantic) issue += " usage=unavailable semantic_index=unavailable";
                throw Failure{std::move(issue)};
            }
            if (!point_size) position = true;
        }
        body += ";\n";
    }
    require(vertex ? position : color, "required stage output is absent");
    body += "    " + stage.function_name + "(" + arguments + ");\n";
    index = 0U;
    for (const auto& port : stage.ports) {
        const auto local = std::string(vertex ? "eawr_va" : "eawr_fa") + std::to_string(index++);
        if (port.direction != lower::Direction::output) continue;
        // Compatibility switches triangle draws to points when POINT_SIZE is used.
        // The qualified producer default stays local to the translated stage.
        if (port.builtin == lower::Builtin::point_size) continue;
        if (port.builtin == lower::Builtin::position) body += std::string(shadow_position_guard)
            + "    } else {\n"
            "        POSITION = " + local + ";\n"
            "        POSITION.y *= sign(PROJECTION_MATRIX[1][1]);\n"
            "        POSITION.z = CLIP_SPACE_FAR < 0.0 ? " + depth_expression(true) + " : " + depth_expression(false) + ";\n"
            "    }\n";
        else if (vertex) {
            const auto found = widths.find(link_key(artifact, port));
            const auto width = found != widths.end() ? found->second : port.type.width;
            body += "    " + varying(artifact, port) + " = " + padded(local, port.type.width, width, port) + ";\n";
            const auto& reflected = interface_port(artifact, port);
            if (!fogged && reflected.source.semantic && reflected.source.semantic->usage == usage_fog
                && reflected.source.semantic->index == 0U && port.type.scalar == lower::Scalar::floating) {
                fogged = true;
                declarations += "varying float " + std::string(fog_factor_varying) + ";\nglobal uniform vec3 "
                    + std::string(fog_color_uniform) + ";\nglobal uniform float " + std::string(fog_enabled_uniform) + ";\n";
                body += "    " + std::string(fog_factor_varying) + " = clamp(" + local + (port.type.width == 1U ? "" : ".x") + ", 0.0, 1.0);\n";
            }
        }
        else {
            body += "    ALBEDO = " + (variant.blend == RenderVariant::Blend::multiply ? "clamp(" + local + ".rgb, vec3(0.0), vec3(1.0))" : local + ".rgb") + ";\n";
            if (fogged && fog_blends(variant)) body += "    ALBEDO = mix(" + std::string(fog_color_uniform) + ", ALBEDO, mix(1.0, "
                + std::string(fog_factor_varying) + ", " + std::string(fog_enabled_uniform) + "));\n";
            body += alpha_epilogue(variant, local);
        }
    }
}
LinkWidths link(const runtime::StageArtifact& vertex_artifact, const lower::LoweredStage& vertex,
    const runtime::StageArtifact& fragment_artifact, const lower::LoweredStage& fragment) {
    LinkWidths widths;
    for (const auto& input : fragment.ports) {
        if (input.direction != lower::Direction::input || input.builtin != lower::Builtin::none) continue;
        const auto wanted = link_key(fragment_artifact, input);
        const lower::Port* found{};
        for (const auto& output : vertex.ports) {
            if (output.direction != lower::Direction::output || output.builtin != lower::Builtin::none
                || link_key(vertex_artifact, output) != wanted) continue;
            // The message names the ports, so it is built only once a second output matches (found is null before that).
            if (found) throw Failure{"ambiguous stage link: input " + input.source_name + " (" + type_name(input.type) + " at location "
                + std::to_string(wanted.first) + " component " + std::to_string(wanted.second)
                + ") matches outputs " + found->source_name + " (" + type_name(found->type) + ") and " + output.source_name
                + " (" + type_name(output.type) + ")"};
            found = &output;
        }
        // Direct3D 9 leaves a vertex output component the program never wrote undefined, and gives it no default. A pixel
        // input component that reaches an output must therefore have been written; the lowerer's read_mask holds only those.
        if (!found) throw Failure{"stage interfaces do not link: input " + input.source_name + " has no vertex output at location "
            + std::to_string(wanted.first) + " component " + std::to_string(wanted.second)};
        const auto unwritten = input.read_mask & ~found->written_mask;
        if (unwritten != 0U) throw Failure{"stage interfaces do not link: input " + input.source_name + " reads components "
            + std::to_string(unwritten) + " (mask) that vertex output " + found->source_name + " never wrote (written "
            + std::to_string(found->written_mask) + ")"};
        require(found->type.scalar == input.type.scalar && found->interpolation == input.interpolation
            && found->centroid == input.centroid
            && (found->type.width == input.type.width || input.type.scalar == lower::Scalar::floating),
            "stage interfaces do not link: type or interpolation differs");
        widths[wanted] = std::max(found->type.width, input.type.width);
    }
    return widths;
}
std::string sampler_hints(const assets::EffectView& effect, const shader_bindings::SamplerBinding& binding) {
    require(binding.elements.size() == 1U && binding.value < effect.values.size()
        && effect.values[binding.value].sampler_elements.size() == 1U, "unsupported sampler array");
    const auto normalized = shader_states::normalize_sampler(effect, effect.values[binding.value].sampler_elements[0U]);
    if (!normalized || normalized.value().requires_evaluation) {
        // Evidence only: which sampler states are not literals and what assigns them.
        std::string detail = "unsupported dynamic sampler state";
        if (!normalized) detail += " (" + normalized.error().message + ")";
        else for (const auto& assignment : normalized.value().assignments) {
            if (assignment.literal) continue;
            detail += std::string(" [") + std::string(shader_states::field_name(assignment.field))
                + (assignment.parameter ? " parameter " + std::to_string(*assignment.parameter) : std::string())
                + (assignment.expression ? " expression " + std::to_string(*assignment.expression) : std::string()) + "]";
        }
        throw Failure{std::move(detail)};
    }
    auto states = shader_states::sampler_defaults();
    for (const auto& assignment : normalized.value().assignments) {
        require(assignment.literal.has_value(), "unresolved sampler state");
        const auto found = std::find_if(states.begin(), states.end(), [&](const auto& item) { return item.field == assignment.field; });
        require(found != states.end(), "unknown sampler state"); found->literal = *assignment.literal;
    }
    const auto value = [&](shader_states::Field field) -> const shader_states::Literal& {
        return std::find_if(states.begin(), states.end(), [&](const auto& item) { return item.field == field; })->literal;
    };
    using namespace shader_states;
    const auto* address = std::get_if<Address>(&value(Field::address_u));
    const auto* minimum = std::get_if<Filter>(&value(Field::min_filter));
    const auto* mipmap = std::get_if<Filter>(&value(Field::mip_filter));
    require(address && minimum && mipmap, "sampler state literal type is incompatible", diagnostic_codes::resource);
    const auto u = *address;
    require(value(Field::address_u) == value(Field::address_v) && (u == Address::wrap || u == Address::clamp),
        "sampler addressing is not representable");
    const auto min = *minimum;
    const auto mip = *mipmap;
    const auto text = [&](Field field) { return std::string(field_name(field)) + "=" + literal_text(value(field)); };
    // ANISOTROPIC minification with a linear or anisotropic magnification and an anisotropic or linear mip selection is the
    // viewer's anisotropic sampling (its level is the viewport render profile's, as for the hand adapters); the effect's own
    // MaxAnisotropy is that profile's job. The original hands the effect's sampler states to the Direct3D 9 device unchanged,
    // and the viewer's anisotropic sampling magnifies linearly whichever of the two the effect names.
    const bool anisotropic = min == Filter::anisotropic
        && (value(Field::mag_filter) == Literal{Filter::anisotropic} || value(Field::mag_filter) == Literal{Filter::linear})
        && (mip == Filter::anisotropic || mip == Filter::linear);
    require(anisotropic || (value(Field::min_filter) == value(Field::mag_filter) && (min == Filter::point || min == Filter::linear)
        && (mip == Filter::none || mip == Filter::linear)), "sampler filtering is not representable: " + text(Field::min_filter) + ","
            + text(Field::mag_filter) + "," + text(Field::mip_filter) + "," + text(Field::anisotropy));
    require(value(Field::lod_bias) == Literal{0.0F} && value(Field::max_mip) == Literal{std::uint32_t{0U}}
        && (anisotropic || value(Field::anisotropy) == Literal{std::uint32_t{1U}}) && value(Field::srgb_texture) == Literal{false},
        "sampler LOD or color conversion is not qualified: " + text(Field::lod_bias) + "," + text(Field::max_mip) + ","
            + text(Field::anisotropy) + "," + text(Field::srgb_texture));
    if (anisotropic) return std::string("filter_linear_mipmap_anisotropic") + (u == Address::wrap ? ", repeat_enable" : ", repeat_disable");
    return std::string(min == Filter::point ? "filter_nearest" : "filter_linear")
        + (mip == Filter::none ? "" : "_mipmap") + (u == Address::wrap ? ", repeat_enable" : ", repeat_disable");
}
// Whether the effect parameter at `index` is the engine-fed team colour (see Program::colorization).
bool is_colorization(const assets::EffectView& effect, std::size_t index) {
    if (index >= effect.parameters.size() || effect.parameters[index].value >= effect.values.size()) return false;
    const auto& value = effect.values[effect.parameters[index].value];
    return value.type < effect.types.size() && effect.types[value.type].name == colorization_parameter;
}
Stage uniforms(const assets::EffectView& effect, const assets::EffectProgram& program,
    const runtime::StageArtifact& artifact, const lower::LoweredStage& lowered,
    shader_evaluation::Plan updates, std::string& declarations, Program& output) {
    auto& material = output.material;
    const auto bindings = shader_bindings::make_program_bindings(effect, program);
    require(bool(bindings), "stage has no typed binding plan");
    Stage out; out.updates = std::move(updates);
    for (const auto& uniform : lowered.uniforms) {
        if (uniform.read_mask == 0U) continue;
        if (uniform.type.scalar == lower::Scalar::sampler_2d) {
            const runtime::ReflectedResource* combined{};
            for (const auto& resource : artifact.reflection.resources) if (resource.emitted_name == uniform.source_name) {
                require(!combined, "ambiguous reflected sampler"); combined = &resource;
            }
            if (!(combined && combined->kind == runtime::ResourceKind::combined_sampler && combined->type < artifact.reflection.types.size())) {
                // Evidence only: the uniform's names, what was found, and every reflected resource's name and kind.
                std::string detail = "sampler has no combined resource reflection (uniform " + uniform.source_name + "/" + uniform.emitted_name
                    + (combined ? "; found kind " + std::to_string(static_cast<int>(combined->kind)) + " type " + std::to_string(combined->type)
                                    + " of " + std::to_string(artifact.reflection.types.size()) : std::string("; not found"))
                    + "; resources";
                for (const auto& resource : artifact.reflection.resources)
                    detail += " " + resource.source_name + "/" + resource.emitted_name + ":" + std::to_string(static_cast<int>(resource.kind));
                detail += "; combined relations " + std::to_string(artifact.reflection.combined_samplers.size()) + "; glsl uniforms";
                for (std::size_t at = 0U, lines = 0U; at < artifact.glsl.size() && lines < 8U;) {
                    const auto end = std::min(artifact.glsl.find('\n', at), artifact.glsl.size());
                    const auto line = artifact.glsl.substr(at, end - at);
                    if (line.find("uniform") != std::string::npos) { detail += " [" + line.substr(0U, 100U) + "]"; ++lines; }
                    at = end + 1U;
                }
                throw Failure{std::move(detail)};
            }
            const auto& image = artifact.reflection.types[combined->type];
            require(image.kind == runtime::TypeKind::sampled_image && image.image && image.image->dimension == runtime::ImageDimension::d2 && !image.image->arrayed
                && !image.image->multisampled && !image.image->depth && !image.image->storage,
                "unsupported sampler image shape");
            const auto combined_index = static_cast<runtime::ResourceIndex>(combined - artifact.reflection.resources.data());
            const runtime::SourceRegister* source{};
            for (const auto& relation : artifact.reflection.combined_samplers) if (relation.combined == combined_index) {
                require(!source && relation.sampler < artifact.reflection.resources.size(), "ambiguous sampler relationship");
                const auto& sampler = artifact.reflection.resources[relation.sampler];
                require(sampler.source_register.has_value(), "sampler register identity is unavailable");
                source = &*sampler.source_register;
            }
            require(source && source->kind == runtime::RegisterKind::sampler && source->space == 0U,
                "sampler source register is unavailable");
            const shader_bindings::SamplerBinding* selected{};
            for (const auto& binding : bindings.value().samplers) if (binding.first_register == source->index) {
                require(!selected, "ambiguous typed sampler binding"); selected = &binding;
            }
            require(selected && selected->register_count == 1U && selected->elements.size() == 1U
                && selected->elements[0U].texture.has_value(), "sampler has no typed texture binding");
            const auto& texture = *selected->elements[0U].texture;
            // A texture the effect leaves without a default is supplied by the material's parameter of that name at draw
            // (the route refuses the surface if the material names none); only a texture with neither is unbound here.
            require(texture.engine_input || !texture.default_name.empty() || texture.parameter,
                "sampler texture resource is unbound", diagnostic_codes::resource);
            require(texture.kind == assets::EffectValueKind::texture || texture.kind == assets::EffectValueKind::texture_2d,
                "typed texture cannot supply a two-dimensional sampler", diagnostic_codes::resource);
            std::string parameter;
            if (texture.parameter) {
                require(*texture.parameter < effect.parameters.size(), "texture parameter is invalid");
                const auto value = effect.parameters[*texture.parameter].value;
                require(value < effect.values.size() && effect.values[value].type < effect.types.size(), "texture parameter type is invalid");
                parameter = effect.types[effect.values[value].type].name;
            }
            declarations += "uniform sampler2D " + uniform.emitted_name + " : " + sampler_hints(effect, *selected) + ";\n";
            output.textures.push_back({uniform.emitted_name, std::move(parameter), texture.default_name, texture.engine_input});
            material.bindings.push_back({uniform.emitted_name, texture.default_name});
            continue;
        }
        require(uniform.type.scalar == lower::Scalar::floating || uniform.type.width == 1U,
            "vector integer uniforms are not supported by material bindings");
        const runtime::ReflectedResource* resource{};
        for (const auto& candidate : artifact.reflection.resources) {
            if (candidate.emitted_name != uniform.source_name || !candidate.binding
                || (uniform.layout.binding && candidate.binding->binding != *uniform.layout.binding)
                || (uniform.layout.descriptor_set && candidate.binding->descriptor_set != *uniform.layout.descriptor_set)) continue;
            require(!resource, "ambiguous uniform resource"); resource = &candidate;
        }
        require(resource && resource->kind == runtime::ResourceKind::uniform_buffer && resource->source_register
            && resource->source_register->space == 0U && resource->source_register->index == 0U
            && resource->type < artifact.reflection.types.size(), "uniform bank has no source register association");
        const auto& block = artifact.reflection.types[resource->type];
        require(block.kind == runtime::TypeKind::structure && block.array_dimensions.empty(), "unsupported uniform bank type");
        const runtime::TypeMember* member{};
        for (const auto& candidate : block.members) if (candidate.name == uniform.member_name) {
            require(!member, "ambiguous uniform bank member"); member = &candidate;
        }
        require(member && member->byte_offset && member->type < artifact.reflection.types.size(), "uniform bank member has no offset");
        const auto& shape = artifact.reflection.types[member->type];
        const auto expected_scalar = uniform.type.scalar == lower::Scalar::floating ? runtime::ScalarKind::floating
            : uniform.type.scalar == lower::Scalar::boolean ? runtime::ScalarKind::boolean
            : uniform.type.scalar == lower::Scalar::signed_integer ? runtime::ScalarKind::signed_integer : runtime::ScalarKind::unsigned_integer;
        require(shape.kind == runtime::TypeKind::scalar_vector_matrix && shape.columns == 1U
            && shape.bit_width == 32U && shape.vector_width == uniform.type.width && shape.scalar == expected_scalar,
            "uniform member shape mismatch");
        auto offset = *member->byte_offset;
        if (uniform.element) {
            require(shape.array_stride && shape.array_dimensions.size() == 1U && shape.array_dimensions[0U].literal_count
                && *uniform.element < *shape.array_dimensions[0U].literal_count, "uniform bank array layout is unavailable");
            offset += std::uint64_t{*uniform.element} * *shape.array_stride;
        } else require(shape.array_dimensions.empty(), "uniform bank array identity mismatch");
        const auto bank = resource->source_register->kind;
        const auto registers = bank == runtime::RegisterKind::float_constant_bank ? assets::EffectRegisterSet::floating4
            : bank == runtime::RegisterKind::integer_constant_bank ? assets::EffectRegisterSet::integer4 : assets::EffectRegisterSet::boolean;
        require(bank == runtime::RegisterKind::float_constant_bank || bank == runtime::RegisterKind::integer_constant_bank
            || bank == runtime::RegisterKind::boolean_constant_bank, "uniform resource is not a constant bank");
        const std::uint64_t stride = registers == assets::EffectRegisterSet::boolean ? 4U : 16U;
        require(offset % stride == 0U, "unaligned source register bank member");
        const auto reg = offset / stride;
        const shader_evaluation::Uniform* binding{};
        for (const auto& candidate : out.updates.uniforms) if (candidate.binding.register_set == registers
            && reg >= candidate.binding.first_register && reg - candidate.binding.first_register < candidate.binding.register_count) {
            require(!binding, "ambiguous constant bank binding"); binding = &candidate;
        }
        require(binding != nullptr, "source register has no typed constant binding");
        const auto word = binding->offset + static_cast<std::size_t>((reg - binding->binding.first_register) * stride / 4U);
        require(word <= out.updates.words && uniform.type.width <= out.updates.words - word
            && word >= binding->offset && word - binding->offset + uniform.type.width <= binding->words,
            "uniform register exceeds update plan");
        const auto instance_engine = [](shader_bindings::EngineInput input) {
            using E = shader_bindings::EngineInput;
            return input == E::world || input == E::world_view || input == E::world_view_projection
                || input == E::world_inverse || input == E::world_view_inverse || input == E::eye_object_position
                || input == E::sun_object_direction || input == E::light_scale || input == E::distance_fade
                || input == E::skin_palette;
        };
        // The team colour differs per entity, so what reads it is written per instance, never into the shared material.
        const bool per_instance = binding->binding.update == shader_bindings::UpdateDomain::instance
            || std::any_of(binding->operand.parameters.begin(), binding->operand.parameters.end(),
                [&](const auto& item) {
                    return item.engine_input ? instance_engine(*item.engine_input) : is_colorization(effect, item.parameter);
                });
        auto& values = per_instance ? output.instance_defaults : material.bindings;
        require(!per_instance || values.size() < 16U, "instance uniform slot budget exceeded", diagnostic_codes::limit);
        declarations += std::string(per_instance ? "instance uniform " : "uniform ") + type_name(uniform.type) + " "
            + uniform.emitted_name + (per_instance ? " : instance_index(" + std::to_string(values.size()) + ")" : "") + ";\n";
        out.uniforms.push_back({uniform.emitted_name, uniform.type, word, values.size(), per_instance});
        assets::ParameterValue initial = std::int32_t{0};
        if (uniform.type.scalar == lower::Scalar::floating) {
            if (uniform.type.width == 1U) initial = 0.0F;
            else if (uniform.type.width < 4U) initial = assets::Vec3f{};
            else initial = assets::Vec4f{};
        }
        values.push_back({uniform.emitted_name, initial});
    }
    return out;
}
void write(const Stage& stage, const shader_evaluation::Output& output, MaterialDescription& material,
    std::vector<MaterialBinding>& parameters) {
    for (const auto& uniform : stage.uniforms) {
        auto& value = (uniform.instance ? parameters : material.bindings)[uniform.binding].value;
        const auto word = uniform.word;
        if (uniform.type.scalar == lower::Scalar::boolean) value = std::int32_t{output.words[word] != 0U ? 1 : 0};
        else if (uniform.type.scalar == lower::Scalar::signed_integer) value = std::bit_cast<std::int32_t>(output.words[word]);
        else if (uniform.type.scalar == lower::Scalar::unsigned_integer) {
            require(output.words[word] <= 0x7fffffffU, "unsigned uniform exceeds material integer range");
            value = static_cast<std::int32_t>(output.words[word]);
        } else {
            const auto f = [&](std::size_t component) { return std::bit_cast<float>(output.words[word + component]); };
            switch (uniform.type.width) {
            case 1U: value = f(0U); break;
            case 2U: value = assets::Vec3f{f(0U), f(1U), 0.0F}; break;
            case 3U: value = assets::Vec3f{f(0U), f(1U), f(2U)}; break;
            case 4U: value = assets::Vec4f{f(0U), f(1U), f(2U), f(3U)}; break;
            default: throw Failure{"uniform width is invalid"};
            }
        }
    }
}
} // namespace

Result<Program> assemble(const assets::EffectView& effect, const runtime::StageArtifact& vertex,
    const runtime::StageArtifact& fragment, const shader_techniques::PassBoundary& pass, Limits limits) {
    try {
        require(vertex.stage == assets::EffectProgramStage::vertex && fragment.stage == assets::EffectProgramStage::pixel,
            "material stage kinds disagree");
        constexpr std::array required{runtime::VariantToken::desktop_glsl_330, runtime::VariantToken::preserve_clip_depth,
            runtime::VariantToken::preserve_vertex_y, runtime::VariantToken::uniform_blocks, runtime::VariantToken::combine_image_samplers};
        require(std::ranges::equal(vertex.identity.selected_variants, required) && std::ranges::equal(fragment.identity.selected_variants, required),
            "material stage coordinate/binding variants disagree with the wrapper");
        require(vertex.glsl.size() <= limits.source_bytes && fragment.glsl.size() <= limits.source_bytes - vertex.glsl.size(),
            "material source byte budget exceeded");
        const auto blend_state = blend_choice_state(pass);
        // A parameter-set blend switch is realized as two materials; this one is the blend-off material.
        const auto variant = qualify_states(pass, blend_state ? std::optional<bool>{false} : std::nullopt, &effect);
        const auto vs = lower::lower_stage(vertex.glsl, lower::Stage::vertex);
        if (!vs) return Result<Program>::failure(vs.error());
        const auto fs = lower::lower_stage(fragment.glsl, lower::Stage::fragment);
        if (!fs) return Result<Program>::failure(fs.error());
        require(vs.value().ports.size() <= limits.ports && fs.value().ports.size() <= limits.ports
            && vs.value().uniforms.size() <= limits.uniforms && fs.value().uniforms.size() <= limits.uniforms,
            "material metadata budget exceeded");
        const auto widths = link(vertex, vs.value(), fragment, fs.value());
        const auto program = [&](const std::optional<assets::EffectShaderAssignment>& assignment,
            const runtime::StageArtifact& artifact) -> const assets::EffectProgram& {
            require(assignment && assignment->kind == assets::EffectShaderAssignmentKind::program && assignment->descriptor
                && *assignment->descriptor < effect.programs.size(), "pass has no concrete stage descriptor");
            const auto& result = effect.programs[*assignment->descriptor];
            require(result.stage == artifact.stage && result.major == artifact.source_major && result.minor == artifact.source_minor
                && std::ranges::equal(result.bytes, artifact.compiled_stage), "stage artifact does not match selected pass");
            return result;
        };
        const auto& vp = program(pass.vertex, vertex); const auto& fp = program(pass.pixel, fragment);
        auto vu = shader_evaluation::prepare(effect, vp, pass.assignments);
        if (!vu) return Result<Program>::failure(vu.error());
        auto fu = shader_evaluation::prepare(effect, fp, pass.assignments);
        if (!fu) return Result<Program>::failure(fu.error());
        Program out;
        out.material.route = MaterialRoute::modern_spatial;
        std::string declarations = "vec3 eawr_asset_vector(vec3 value) { return vec3(value.x, -value.z, value.y); }\n";
        std::string vbody, fbody;
        out.vertex = uniforms(effect, vp, vertex, vs.value(), std::move(vu).value(), declarations, out);
        out.fragment = uniforms(effect, fp, fragment, fs.value(), std::move(fu).value(), declarations, out);
        std::set<std::size_t> parameters;
        for (const auto* stage : {&out.vertex, &out.fragment}) for (const auto& uniform : stage->updates.uniforms)
            for (const auto& dependency : uniform.operand.parameters)
                if (!dependency.engine_input) parameters.insert(dependency.parameter);
        require(parameters.size() <= limits.uniforms, "surface parameter recipe budget exceeded", diagnostic_codes::limit);
        for (const auto index : parameters) {
            require(index < effect.parameters.size() && effect.parameters[index].value < effect.values.size(), "surface parameter is invalid");
            const auto& value = effect.values[effect.parameters[index].value];
            require(value.type < effect.types.size(), "surface parameter type is invalid");
            const auto& type = effect.types[value.type];
            out.parameters.push_back({index, std::string(type.name), {type.kind, type.value_class,
                type.rows, type.columns, std::max(1U, type.array_count)}});
            if (is_colorization(effect, index)) out.colorization = index;
        }
        const auto build = [&](const RenderVariant& chosen, MaterialDescription& material) {
            auto text = declarations; std::string vertex_body, fragment_body;
            bool fogged{};
            reconcile_ports(vertex, vs.value(), text, vertex_body, true, out.vertex_semantics, chosen, widths, fogged);
            reconcile_ports(fragment, fs.value(), text, fragment_body, false, out.vertex_semantics, chosen, widths, fogged);
            out.fogged = out.fogged || (fogged && fog_blends(chosen));
            // The mesh upload swaps winding, and native clip positions apply the
            // target Y correction. Baseline source CCW culling therefore maps to
            // Godot front culling rather than its implicit back-cull default.
            material.pass = chosen.pass();
            material.program = "shader_type spatial;\nrender_mode " + render_mode(chosen) + ";\n" + text
                + vs.value().function_source + fs.value().function_source
                + "void vertex() {\n" + vertex_body + "}\nvoid fragment() {\n" + fragment_body + "}\n";
            require(material.program.size() <= limits.source_bytes, "assembled material exceeds source byte budget");
            material.authored_binormals = (out.vertex_semantics & vertex_semantic_bit(usage_binormal, 0U)) != 0U;
        };
        build(variant, out.material);
        if (blend_state) {
            // The fragment stage's evaluated state list carries every pass assignment, in plan order.
            out.blend_state = *blend_state;
            MaterialDescription on;
            build(qualify_states(pass, true), on);
            out.blend_on_pass = on.pass; out.blend_on_program = std::move(on.program);
        }
        out.retained_bytes = program_bytes(out);
        return Result<Program>::success(std::move(out));
    } catch (const Failure& failure) {
        return Result<Program>::failure(shader_detail::diagnostic(effect.source, failure.code, failure.message, 0U));
    }
}
std::string vertex_semantic_names(const std::uint32_t mask) {
    static constexpr std::array<std::string_view, 16U> names{"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE",
        "TEXCOORD", "TANGENT", "BINORMAL", "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH", "SAMPLE", "?14", "?15"};
    std::string out;
    for (std::uint32_t usage = 0U; usage < 16U; ++usage) for (std::uint32_t index = 0U; index < 2U; ++index)
        if (mask & vertex_semantic_bit(usage, index)) out += (out.empty() ? "" : " ") + std::string(names[usage]) + std::to_string(index);
    return out;
}
Instance make_instance(const Program& program) {
    return {program.material, shader_evaluation::make_output(program.vertex.updates),
        shader_evaluation::make_output(program.fragment.updates), program.instance_defaults, false, false};
}
Result<void> update(const Program& program, shader_evaluation::Inputs inputs, Instance& instance) {
    instance.valid = false;
    if (instance.material.bindings.size() != program.material.bindings.size() || instance.parameters.size() != program.instance_defaults.size())
        return Result<void>::failure(shader_detail::diagnostic(program.vertex.updates.source,
            "EAWR-SHADER-MATERIAL-0001", "material update buffers do not match the program", 0U));
    auto result = shader_evaluation::update(program.vertex.updates, inputs, instance.vertex);
    if (!result) return result;
    result = shader_evaluation::update(program.fragment.updates, inputs, instance.fragment);
    if (!result) return result;
    try {
        if (program.blend_state) {
            if (*program.blend_state >= instance.fragment.states.size()) throw Failure{"blend state index is invalid", diagnostic_codes::state};
            const auto* enabled = std::get_if<bool>(&instance.fragment.states[*program.blend_state]);
            if (enabled == nullptr) throw Failure{"blend state is not a boolean", diagnostic_codes::state};
            if (*enabled != instance.blend_on) {
                instance.blend_on = *enabled;
                instance.material.pass = *enabled ? program.blend_on_pass : program.material.pass;
                instance.material.program = *enabled ? program.blend_on_program : program.material.program;
            }
        }
        write(program.vertex, instance.vertex, instance.material, instance.parameters);
        write(program.fragment, instance.fragment, instance.material, instance.parameters);
        instance.valid = true;
        return Result<void>::success();
    } catch (const Failure& failure) {
        return Result<void>::failure(shader_detail::diagnostic(program.vertex.updates.source,
            "EAWR-SHADER-MATERIAL-0001", failure.message, 0U));
    }
}
} // namespace eawr::presentation::shader_material
