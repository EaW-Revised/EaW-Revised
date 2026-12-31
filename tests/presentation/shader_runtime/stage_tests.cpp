#include "../../../src/presentation/shader_stage/internal.hpp"
#include "../../../src/presentation/shader_stage/reflection_association.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/presentation/shader_stage.hpp"
#include "eawr/presentation/shader_lowering.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace eawr::presentation::shader_runtime;
namespace shader_lowering = eawr::presentation::shader_lowering;
namespace {
void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
void expect_error(const std::vector<StageDiagnostic> &diagnostics,
                  DiagnosticPhase phase, DiagnosticReason reason) {
    check(diagnostics.size() == 1U && diagnostics[0].phase == phase &&
              diagnostics[0].reason == reason,
          "failure phase and reason agree with the reporting contract");
}
std::vector<std::byte> words(std::initializer_list<std::uint32_t> values) {
    std::vector<std::byte> out;
    for (auto word : values)
        for (unsigned shift = 0; shift < 32U; shift += 8)
            out.push_back(static_cast<std::byte>(word >> shift));
    return out;
}
Digest sha(std::span<const std::byte> value) {
    return std::bit_cast<Digest>(eawr::core::sha256(
        {reinterpret_cast<const std::uint8_t *>(value.data()), value.size()}));
}
std::vector<std::byte> vertex() {
    return words({0xfffe0101, 0x1f, 0x80000000, 0x900f0000, 0x01, 0xc00f0000,
                  0x90e40000, 0xffff});
}
StageOptions options() {
    StageOptions out;
    out.required_capabilities = {
        CapabilityToken::d3d_bytecode_to_spirv,
        CapabilityToken::spirv_to_glsl_330,
        CapabilityToken::typed_resource_reflection,
        CapabilityToken::typed_interface_reflection,
        CapabilityToken::combined_sampler_relationships};
    out.variants = {
        VariantToken::desktop_glsl_330, VariantToken::preserve_clip_depth,
        VariantToken::preserve_vertex_y, VariantToken::uniform_blocks,
        VariantToken::combine_image_samplers};
    return out;
}
StageArtifact invented() {
    StageArtifact a;
    a.stage = eawr::assets::EffectProgramStage::vertex;
    a.source_major = 1;
    a.source_minor = 1;
    a.compiled_stage = vertex();
    // Authored wire fixture, never executed as a shader. Public SPIR-V framing:
    // Shader capability, Logical/GLSL450 memory model, empty vertex entry
    // point.
    a.spirv = {
        0x07230203, 0x10000, 0, 5,          0, 0x20011, 1, 0x3000e, 0,      1,
        0x5000f,    0,       1, 0x6e69616d, 0, 0x20013, 2, 0x30021, 3,      2,
        0x50036,    2,       1, 0,          3, 0x200f8, 4, 0x100fd, 0x10038};
    a.glsl = "#version 330 core\nvoid main() {}\n";
    a.options_manifest = {std::byte{'['}, std::byte{']'}};
    a.identity.compiler.public_c_abi.vkd3d_public_api = {2, 1};
    a.identity.compiler.public_c_abi.spirv_cross_c_abi = {0, 61, 0};
    a.identity.compiler.public_c_abi.pointer_bits = 64;
    a.identity.compiler.capabilities = options().required_capabilities;
    a.identity.input_stage_sha256 = sha(a.compiled_stage);
    a.identity.options_manifest_sha256 = sha(a.options_manifest);
    a.identity.selected_variants = options().variants;
    return a;
}
PreparedStageRequest current(const StageArtifact &a) {
    return {{}, a.identity, a.options_manifest};
}
// A stored result is used without a scan only when its plan is what the fixed
// rule makes of the options asked for.
void reuse() {
    const auto asked_for = [](const StageArtifact &a) {
        PreparedStageRequest asked{options(), a.identity, {}};
        asked.canonical_options_manifest =
            detail::options_manifest(asked.resolved_options);
        asked.expected_identity.options_manifest_sha256 =
            sha(asked.canonical_options_manifest);
        return asked;
    };
    const auto with_plan = [](const StageOptions &plan) {
        auto a = invented();
        a.options_manifest = detail::options_manifest(plan);
        a.identity.options_manifest_sha256 = sha(a.options_manifest);
        return a;
    };
    const auto used = [&](const StageArtifact &a) {
        const auto encoded = encode_stage_result(a);
        check(encoded.bytes.has_value(), "the plan fixture has an envelope");
        return reuse_stage_result(*encoded.bytes, asked_for(a));
    };
    auto plan = options();
    plan.bindings = {{{RegisterKind::float_constant_bank, 0, 0}, {0, 0}},
                     {{RegisterKind::texture, 0, 0}, {0, 1}},
                     {{RegisterKind::texture, 0, 3}, {0, 2}},
                     {{RegisterKind::sampler, 0, 0}, {0, 3}}};
    plan.combined_bindings = {{{RegisterKind::texture, 0, 0},
                               {RegisterKind::sampler, 0, 0},
                               {0, 4}},
                              {{RegisterKind::texture, 0, 3},
                               {RegisterKind::sampler, 0, 0},
                               {0, 5}}};
    const auto good = with_plan(plan);
    const auto encoded = encode_stage_result(good);
    const auto reused = used(good);
    check(reused.artifact &&
              encode_stage_result(*reused.artifact).bytes == encoded.bytes,
          "a stored result is reused unchanged without a scan");
    check(decode_stage_result(*encoded.bytes, current(good)).artifact &&
              !decode_stage_result(*encoded.bytes, asked_for(good)).artifact,
          "a request without its resolved plan needs the reuse check");
    for (std::size_t i = 0; i < encoded.bytes->size(); ++i) {
        auto corrupted = *encoded.bytes;
        corrupted[i] ^= std::byte{1};
        check(!reuse_stage_result(corrupted, asked_for(good)).artifact,
              "every single-byte corruption is refused on reuse too");
    }
    const auto refused = [&](const char *message, const auto &change) {
        auto changed = plan;
        change(changed);
        const auto result = used(with_plan(changed));
        check(!result.artifact, message);
        expect_error(result.diagnostics, DiagnosticPhase::cache_read,
                     DiagnosticReason::invalid_cached_result);
    };
    refused("a missing capability", [](StageOptions &o) {
        o.required_capabilities.pop_back();
    });
    refused("another variant", [](StageOptions &o) {
        o.variants[1] = VariantToken::fixup_clip_depth;
    });
    refused("another schema version",
            [](StageOptions &o) { o.binding_plan_version = 2; });
    refused("a duplicate source",
            [](StageOptions &o) { o.bindings[2].source.index = 0; });
    refused("unsorted sources", [](StageOptions &o) {
        std::swap(o.bindings[1].source, o.bindings[2].source);
    });
    refused("a target that skips a number",
            [](StageOptions &o) { o.bindings[3].target.binding = 9; });
    refused("another descriptor set",
            [](StageOptions &o) { o.bindings[0].target.descriptor_set = 1; });
    refused("a constant bank with an index",
            [](StageOptions &o) { o.bindings[0].source.index = 1; });
    refused("a pair with a taken target", [](StageOptions &o) {
        o.combined_bindings[0].target.binding = 3;
    });
    refused("a pair of two textures", [](StageOptions &o) {
        o.combined_bindings[1].sampler.kind = RegisterKind::texture;
    });
    auto spelled = good;
    spelled.options_manifest.push_back(std::byte{' '});
    spelled.identity.options_manifest_sha256 = sha(spelled.options_manifest);
    check(!used(spelled).artifact, "a manifest in another spelling is refused");

    // The reflected resources against the plan.
    auto reflected = good;
    ReflectedType scalar;
    scalar.scalar = ScalarKind::floating;
    scalar.bit_width = 32;
    reflected.reflection.types = {scalar};
    ReflectedResource buffer;
    buffer.kind = ResourceKind::uniform_buffer;
    buffer.binding = BindingPoint{0, 0};
    buffer.source_register =
        SourceRegister{RegisterKind::float_constant_bank, 0, 0};
    reflected.reflection.resources = {buffer};
    check(used(reflected).artifact.has_value(),
          "a resource that stands in the plan is accepted");
    reflected.reflection.resources[0].binding = BindingPoint{0, 7};
    check(!used(reflected).artifact, "a resource outside the plan is refused");
    reflected.reflection.resources[0] = buffer;
    reflected.reflection.resources[0].source_register->kind =
        RegisterKind::integer_constant_bank;
    check(!used(reflected).artifact,
          "a resource with another source register is refused");
    // Material admission would refuse such a buffer at every start while the
    // entry stays a hit.
    reflected.reflection.resources[0] = buffer;
    reflected.reflection.resources[0].binding.reset();
    check(!used(reflected).artifact, "a resource without a place is refused");
    reflected.reflection.resources[0].source_register.reset();
    check(!used(reflected).artifact,
          "a resource without a place and a source register is refused");
    reflected.reflection.resources[0] = buffer;
    reflected.reflection.resources[0].source_register.reset();
    check(!used(reflected).artifact,
          "a resource without a source register is refused");
    ReflectedResource image, sampler, combined;
    image.kind = ResourceKind::separate_image;
    image.binding = BindingPoint{0, 1};
    image.source_register = SourceRegister{RegisterKind::texture, 0, 0};
    sampler.kind = ResourceKind::separate_sampler;
    sampler.binding = BindingPoint{0, 3};
    sampler.source_register = SourceRegister{RegisterKind::sampler, 0, 0};
    combined.kind = ResourceKind::combined_sampler;
    combined.binding = BindingPoint{0, 4};
    reflected.reflection.resources = {buffer, image, sampler, combined};
    reflected.reflection.combined_samplers = {{3, 1, 2}};
    check(used(reflected).artifact.has_value(),
          "a combined sampler with its pair is accepted");
    auto lone = reflected;
    lone.reflection.combined_samplers.clear();
    check(!used(lone).artifact, "a combined sampler without a pair is refused");
    lone = reflected;
    lone.reflection.combined_samplers.push_back({3, 1, 2});
    check(!used(lone).artifact, "a combined sampler with two pairs is refused");
    lone = reflected;
    lone.reflection.resources[3].binding.reset();
    check(!used(lone).artifact,
          "a combined sampler without a place is refused");
    auto other = asked_for(good);
    other.expected_identity.compiler.package_lock_sha256[0] ^= std::byte{1};
    check(!reuse_stage_result(*encoded.bytes, other).artifact,
          "reuse requires the current package identity");
    other = asked_for(good);
    other.expected_identity.input_stage_sha256[0] ^= std::byte{1};
    check(!reuse_stage_result(*encoded.bytes, other).artifact,
          "reuse requires the current stage bytes");
}
void codec() {
    const auto a = invented();
    auto encoded = encode_stage_result(a);
    check(encoded.bytes.has_value(), "invented complete envelope");
    auto decoded = decode_stage_result(*encoded.bytes, current(a));
    check(decoded.artifact.has_value(), "owned round trip");
    check(decoded.artifact->compiled_stage == a.compiled_stage &&
              decoded.artifact->spirv == a.spirv &&
              decoded.artifact->glsl == a.glsl,
          "all owned sections survive");
    const auto view = view_stage_program(*decoded.artifact);
    check(bool(view) && view.value().bytes.data() ==
                            decoded.artifact->compiled_stage.data(),
          "P1 view borrows decoded owner");
    auto second = encode_stage_result(*decoded.artifact);
    check(second.bytes == encoded.bytes, "canonical re-encode");
    const auto hash = eawr::core::sha256_hex(
        {reinterpret_cast<const std::uint8_t *>(encoded.bytes->data()),
         encoded.bytes->size()});
    check(
        hash ==
            "2308d4c81bfe33f39963864484d3e66699feb687f31ea9f8975216b8a0c29e51",
        "independently pinned version-one wire digest");
    for (std::size_t i = 0; i < encoded.bytes->size(); ++i) {
        auto corrupted = *encoded.bytes;
        corrupted[i] ^= std::byte{1};
        const auto refused = decode_stage_result(corrupted, current(a));
        check(!refused.artifact && refused.diagnostics.size() == 1U &&
                  refused.diagnostics[0].phase == DiagnosticPhase::cache_read &&
                  (refused.diagnostics[0].reason ==
                       DiagnosticReason::invalid_cached_result ||
                   refused.diagnostics[0].reason ==
                       DiagnosticReason::budget_exceeded),
              "every single-byte corruption is a recoverable cache refusal");
    }
    for (const auto size : {0U, 8U, 39U, 40U}) {
        const auto refused = decode_stage_result(
            std::span(*encoded.bytes).first(size), current(a));
        check(!refused.artifact, "truncation refused");
        expect_error(refused.diagnostics, DiagnosticPhase::cache_read,
                     DiagnosticReason::invalid_cached_result);
    }
    auto trailing = *encoded.bytes;
    trailing.push_back(std::byte{});
    check(!decode_stage_result(trailing, current(a)).artifact,
          "trailing byte refused");
    auto expected = current(a);
    expected.expected_identity.compiler.package_lock_sha256[0] ^= std::byte{1};
    check(!decode_stage_result(*encoded.bytes, expected).artifact,
          "current package identity required");
    expected = current(a);
    expected.expected_identity.compiler.public_c_abi.manifest_sha256[0] ^=
        std::byte{1};
    check(!decode_stage_result(*encoded.bytes, expected).artifact,
          "current ABI identity required");
    expected = current(a);
    expected.expected_identity.compiler.capability_manifest_sha256[0] ^=
        std::byte{1};
    check(!decode_stage_result(*encoded.bytes, expected).artifact,
          "current capability identity required");
    expected = current(a);
    expected.expected_identity.input_stage_sha256[0] ^= std::byte{1};
    check(!decode_stage_result(*encoded.bytes, expected).artifact,
          "current input identity required");
    expected = current(a);
    expected.canonical_options_manifest.push_back(std::byte{' '});
    check(!decode_stage_result(*encoded.bytes, expected).artifact,
          "current options required");
    StageLimits small;
    small.envelope_bytes = 39;
    const auto cache_budget =
        decode_stage_result(*encoded.bytes, current(a), small);
    check(!cache_budget.artifact, "entry budget");
    expect_error(cache_budget.diagnostics, DiagnosticPhase::cache_read,
                 DiagnosticReason::budget_exceeded);
    small = {};
    small.input_bytes = 1;
    check(!encode_stage_result(a, small).bytes, "stage budget");
    small = {};
    small.cancelled = [](void *) { return true; };
    const auto cache_cancelled =
        decode_stage_result(*encoded.bytes, current(a), small);
    check(!cache_cancelled.artifact, "cancelled decode");
    expect_error(cache_cancelled.diagnostics, DiagnosticPhase::cache_read,
                 DiagnosticReason::cancelled);
    auto bad = a;
    bad.spirv[0] = 0;
    auto fresh_failure = encode_stage_result(bad);
    check(!fresh_failure.bytes, "fresh malformed SPIR-V refused");
    expect_error(fresh_failure.diagnostics, DiagnosticPhase::reflection,
                 DiagnosticReason::backend_failure);
    bad = a;
    ReflectedType cycle;
    cycle.kind = TypeKind::structure;
    cycle.members.push_back({"loop", 0, {}, {}, {}, false});
    bad.reflection.types.push_back(cycle);
    check(!encode_stage_result(bad).bytes, "type cycle refused");
    bad = a;
    bad.reflection.resources.push_back(
        {ResourceKind::uniform_buffer, 99, {}, {}, {}, {}, false, false});
    check(!encode_stage_result(bad).bytes, "dangling reflection refused");
    bad = a;
    bad.spirv[10] = 15;
    check(!encode_stage_result(bad).bytes, "zero instruction length refused");
    bad = a;
    bad.spirv[11] = 4;
    check(!encode_stage_result(bad).bytes, "SPIR-V stage mismatch refused");
    bad = a;
    bad.glsl += static_cast<char>(0xff);
    check(!encode_stage_result(bad).bytes, "invalid UTF-8 refused");
    bad = a;
    bad.glsl += '\0';
    check(!encode_stage_result(bad).bytes, "embedded text NUL refused");
    auto typed = a;
    ReflectedType vector_type;
    vector_type.scalar = ScalarKind::floating;
    vector_type.bit_width = 32;
    vector_type.vector_width = 4;
    ReflectedType block;
    block.kind = TypeKind::structure;
    block.declared_byte_size = 64;
    block.members.push_back({"invented_member", 0, 16, 16, 16, true});
    block.array_dimensions.push_back({2, {}});
    block.array_stride = 64;
    typed.reflection.types = {vector_type, block};
    typed.reflection.resources.push_back(
        {ResourceKind::uniform_buffer, 1, "invented_source", "invented_emitted",
         BindingPoint{0, 7},
         SourceRegister{RegisterKind::float_constant_bank, 0, 0}, true, false});
    ReflectedInterface leaf;
    leaf.type = 0;
    leaf.aggregate_type = 1;
    leaf.member_path = {0};
    leaf.location = 3;
    leaf.component = 0;
    leaf.declared_component_mask = 15;
    leaf.interpolation = Interpolation::flat;
    leaf.centroid = true;
    typed.reflection.interfaces.push_back(leaf);
    auto typed_wire = encode_stage_result(typed);
    check(typed_wire.bytes.has_value(), "typed metadata envelope");
    auto typed_result = decode_stage_result(*typed_wire.bytes, current(typed));
    check(typed_result.artifact.has_value(), "typed metadata decode");
    const auto &reflection = typed_result.artifact->reflection;
    check(reflection.types[1].members[0].row_major &&
              reflection.types[1].members[0].byte_offset == 16ULL &&
              reflection.types[1].members[0].matrix_stride == 16U &&
              reflection.types[1].array_dimensions[0].literal_count == 2U &&
              reflection.types[1].array_stride == 64U &&
              reflection.interfaces[0].member_path ==
                  std::vector<std::uint32_t>{0} &&
              reflection.interfaces[0].interpolation == Interpolation::flat &&
              reflection.interfaces[0].centroid &&
              reflection.resources[0].source_register->index == 0U,
          "typed layout, array, bank and interface fields survive");
    const auto dialect = summarize_dialect(
        "/* if(fake){} */\n#version 330 core\nstruct S { vec4 "
        "v; }; uniform B { vec4 x; };\nvoid helper() { if "
        "(true) { for (;;) {} } }\nvoid main() {}\n");
    check(dialect.version_330_core_only && !dialect.extension_directive &&
              dialect.structure_declarations == 1U &&
              dialect.uniform_blocks == 1U && dialect.member_declarations == 2U &&
              dialect.function_definitions == 2U && dialect.conditionals == 1U &&
              dialect.loops == 1U,
          "dialect summary skips comments and records shapes");
    check(!summarize_dialect("#version 330\nvoid main(){}\n")
               .version_330_core_only,
          "plain version spelling remains explicit");
    check(summarize_dialect("#version 330 core\n#extension X : require\n")
              .extension_directive,
          "extension cannot disappear from summary");
    Runtime runtime;
    check(runtime.verified_lock_sha256().empty(),
          "closed runtime has no attestation");
    CompilerSession session(std::move(runtime));
    const auto parsed = eawr::assets::read_shader_program(a.compiled_stage);
    check(bool(parsed), "invented P1 stage");
    const auto missing = prepare_stage(session, parsed.value(), options());
    check(!missing.request, "missing package refuses preparation");
    expect_error(missing.diagnostics, DiagnosticPhase::package_load,
                 DiagnosticReason::dependency_unavailable);
    auto malformed = parsed.value();
    malformed.bytes = std::span(a.compiled_stage).first(4);
    const auto bad_input = prepare_stage(session, malformed, options());
    check(!bad_input.request, "framing refuses before unavailable package");
    expect_error(bad_input.diagnostics, DiagnosticPhase::stage_input,
                 DiagnosticReason::malformed_stage);
    const auto profile_bytes = words({0xfffe0400, 0xffff});
    auto unsupported = parsed.value();
    unsupported.bytes = profile_bytes;
    unsupported.major = 4;
    unsupported.minor = 0;
    const auto bad_profile = prepare_stage(session, unsupported, options());
    check(!bad_profile.request,
          "unsupported profile refuses before unavailable package");
    expect_error(bad_profile.diagnostics, DiagnosticPhase::stage_input,
                 DiagnosticReason::unsupported_profile);
    const auto moved = std::move(session);
    static_cast<void>(moved);
    check(!prepare_stage(session, parsed.value(), options()).request,
          "moved-from session refuses safely");
    StageLimits limits;
    limits.input_bytes = 1;
    CompilerSession bounded(Runtime{}, limits);
    const auto limited = prepare_stage(bounded, parsed.value(), options());
    check(!limited.request && limited.diagnostics[0].reason ==
                                  DiagnosticReason::budget_exceeded,
          "input limit before backend");
    std::cout << "owned envelope: golden identity, all-byte corruption, "
                 "current-identity, framing, graph, UTF-8, limits and dialect "
                 "controls passed\n";
}
namespace tokens {
// Parameter tokens: a register type, its number, and the write mask or the swizzle.
constexpr std::uint32_t token(std::uint32_t type, std::uint32_t number, std::uint32_t low) {
    return 0x80000000U | ((type & 7U) << 28U) | ((type & 24U) << 8U) | (low << 16U) | number;
}
constexpr std::uint32_t to(std::uint32_t type, std::uint32_t number, std::uint32_t mask = 15U) { return token(type, number, mask); }
constexpr std::uint32_t from(std::uint32_t type, std::uint32_t number) { return token(type, number, 0xe4U); }
constexpr std::uint32_t one(std::uint32_t type, std::uint32_t number, std::uint32_t part = 0U) { return token(type, number, part * 0x55U); }
constexpr std::uint32_t indexed = 0x2000U, negative = 0x01000000U, times4 = 0x02000000U, signed_scale = 0x04000000U, by_w = 0x0a000000U,
    saturated = 0x00100000U, paired = 0x40000000U;
// Instructions with the count of their words; the declarations carry their usage or texture kind first.
constexpr std::uint32_t mov = 0x02000001U, add = 0x03000002U, add_indexed = 0x04000002U, dcl = 0x0200001fU, tex = 0x03000042U, texldd = 0x0500005dU, texldl = 0x0300005fU,
    m4x4 = 0x03000014U, m3x2 = 0x03000018U, def = 0x05000051U, mova = 0x0200002eU, rcp = 0x02000006U, crs = 0x03000021U,
    loop = 0x0200001bU, endloop = 0x0000001dU, rep = 0x01000026U, endrep = 0x00000027U, if_true = 0x01000028U, otherwise = 0x0000002aU, endif = 0x0000002bU,
    break_now = 0x0000002cU, position = 0x80000000U, point_size = 0x80000004U, texcoord = 0x80000005U, texture_2d = 0x90000000U, vs1 = 0xfffe0101U,
    vs2 = 0xfffe0200U, vs3 = 0xfffe0300U, ps11 = 0xffff0101U, ps14 = 0xffff0104U, ps2 = 0xffff0200U, ps3 = 0xffff0300U, phase = 0xfffdU, end = 0xffffU;
enum Kind : std::uint32_t { r, v, c, a, oPos, o = 6U, i, oC, s = 10U, b = 14U, aL, vPos = 17U, p = 19U, t = 3U };
} // namespace tokens
// `refusal`: a part of our own check's message, or none for a program that Direct3D 9 allows. `library`: the library refuses it as well.
struct RegisterCase { const char* label; std::vector<std::byte> code; const char* refusal{}; bool library{}; };
std::vector<RegisterCase> register_cases() {
    using namespace tokens;
    const char *number = "number outside", *index = "no address register", *sampler = "without a declared sampler", *matrix = "matrix operands",
        *instruction = "instruction is not on the list", *mask = "write mask", *scale = "result scale", *modifier = "source modifier", *source = "source register",
        *destination = "destination register", *own = "its own destination", *result = "result modifier", *coordinates = "texture coordinates", *declaration = "declaration", *block = "block",
        *controls = "instruction controls", *condition = "condition", *swizzle = "swizzle", *token_form = "operand token", *length = "length", *pair = "may not be paired";
    return {
        {"point size only as an input", words({vs3, dcl, position, to(v, 0), dcl, point_size, to(v, 1), dcl, position, to(o, 0),
            mov, to(o, 0), from(v, 0), end})},
        {"a constant behind a0 and an input behind aL", words({vs3, dcl, position, to(v, 0), dcl, position, to(o, 0),
            mova, to(a, 0, 1), from(v, 0), add_indexed, to(r, 0), from(v, 0), from(c, 4) | indexed, one(a, 0), loop, from(aL, 0), from(i, 0),
            add_indexed, to(r, 0), from(r, 0), from(v, 0) | indexed, one(aL, 0), endloop, mov, to(o, 0), from(r, 0), end})},
        {"a declared texture", words({ps3, dcl, texcoord, to(v, 0), dcl, texture_2d, to(s, 15), tex, to(oC, 0), from(v, 0), from(s, 15), end})},
        {"the last constant", words({vs2, mov, to(oPos, 0), from(c, 255), end})},
        {"a matrix written behind its rows", words({vs2, dcl, position, to(v, 0), m4x4, to(r, 5), from(v, 0), from(r, 1), mov, to(oPos, 0), from(r, 5), end})},
        {"a matrix of four rows", words({vs2, dcl, position, to(v, 0), m4x4, to(oPos, 0), from(v, 0), from(c, 0), end})},
        {"the pixel position", words({ps3, dcl, position, to(vPos, 0, 3), mov, to(oC, 0), from(vPos, 0), end})},
        {"four numbers of a definition that look like registers", words({ps2, def, to(c, 0), 0xf0000fffU, 0xf0000fffU, 0xf0000fffU,
            0xf0000fffU, mov, to(oC, 0), from(c, 0), end})},
        {"a version 1 program without word counts", words({vs1, 0x1fU, position, to(v, 0), 0x51U, to(c, 0), 0U, 0U, 0U, 0x3f800000U,
            1U, to(oPos, 0), from(v, 0), end})},
        {"a bumped texture, then a scaled and limited result", words({ps11, 0x42U, to(t, 0), 0x43U, to(t, 1), from(t, 0),
            5U, to(r, 0) | times4 | saturated, from(t, 1), from(c, 0), end})},
        {"a pair of colour and alpha", words({ps11, 5U, to(r, 0, 7), from(v, 0), from(c, 0), 1U | paired, to(r, 0, 8), from(v, 1), end})},
        {"two phases", words({ps14, 0x40U, to(r, 0, 7), from(t, 0), phase, 0x42U, to(r, 1), from(r, 0), 5U, to(r, 0), from(r, 1), from(v, 0), end})},
        {"a loop with a counter", words({ps3, dcl, texcoord, to(v, 0), 0x05000030U, to(i, 0), 2U, 0U, 1U, 0U, mov, to(r, 0), from(c, 0),
            rep, from(i, 0), add, to(r, 0), from(r, 0), from(v, 0), endrep, mov, to(oC, 0), from(r, 0), end})},
        {"an input number above 15", words({vs3, dcl, position, to(v, 40), mov, to(o, 0), from(v, 40), end}), number},
        {"an output number above 11", words({vs3, dcl, position, to(o, 1200), mov, to(o, 1200), from(c, 0), end}), number},
        {"a temporary above 31", words({vs2, mov, to(oPos, 0), from(r, 700), end}), number},
        {"a constant above the last one", words({ps2, mov, to(oC, 0), from(c, 32), end}), number},
        {"the pixel position in a vertex program", words({vs3, mov, to(o, 0), from(vPos, 0), end}), number},
        {"the pixel position in version 2", words({ps2, mov, to(oC, 0), from(vPos, 0), end}), number},
        {"a temporary as an index", words({vs3, dcl, position, to(o, 0), add_indexed, to(o, 0), from(c, 5) | indexed, one(r, 5), from(c, 0), end}), index, true},
        {"a texture coordinate as an index", words({ps3, dcl, texcoord, to(v, 0), add_indexed, to(oC, 0), from(v, 0) | indexed, one(a, 0), from(c, 0), end}), index, true},
        {"an indexed index", words({vs3, dcl, position, to(o, 0), add_indexed, to(o, 0), from(c, 5) | indexed, one(a, 0) | indexed, from(c, 0), end}), index, true},
        {"a loop counter outside a loop", words({vs3, dcl, position, to(o, 0), add_indexed, to(o, 0), from(c, 5) | indexed, one(aL, 0), from(c, 0), end}), index},
        {"an address register that nothing wrote", words({vs2, add_indexed, to(oPos, 0), from(c, 5) | indexed, one(a, 0), from(c, 0), end}), index},
        {"an indexed temporary", words({vs2, mova, to(a, 0, 1), from(c, 0), add_indexed, to(oPos, 0), from(r, 0) | indexed, one(a, 0), from(c, 0), end}), "may not be indexed"},
        {"a texture read from a temporary", words({ps3, dcl, texcoord, to(v, 0), tex, to(oC, 0), from(v, 0), from(r, 1), end}), sampler, true},
        {"a texture read without a declaration", words({ps3, dcl, texcoord, to(v, 0), tex, to(oC, 0), from(v, 0), from(s, 1), end}), sampler, true},
        {"a read with gradients without a declaration", words({ps3, dcl, texcoord, to(v, 0), texldd, to(oC, 0), from(v, 0), from(s, 1), from(r, 2), from(r, 3), end}), sampler, true},
        {"a read of one level without a declaration", words({vs3, dcl, position, to(v, 0), texldl, to(r, 0), from(v, 0), from(s, 1), end}), sampler, true},
        {"a sign on a texture", words({ps3, dcl, texcoord, to(v, 0), dcl, texture_2d, to(s, 0), tex, to(oC, 0), from(v, 0), from(s, 0) | negative, end}), sampler, true},
        {"a texture declared on a constant", words({ps3, dcl, texture_2d, to(c, 0), mov, to(oC, 0), from(c, 0), end}), declaration, true},
        {"an input that is not declared", words({vs2, mov, to(oPos, 0), from(v, 0), end}), source},
        {"a declaration behind an instruction", words({ps2, mov, to(oC, 0), from(c, 0), dcl, texture_2d, to(s, 0), end}), declaration},
        {"one meaning declared twice", words({vs2, dcl, position, to(v, 0), dcl, position, to(v, 1), mov, to(oPos, 0), from(v, 0), end}), declaration},
        {"a matrix with a part of its rows", words({vs2, dcl, position, to(v, 0), m4x4, to(oPos, 0, 1), from(v, 0), from(c, 0), end}), mask, true},
        {"a sign on a matrix", words({vs2, dcl, position, to(v, 0), m3x2, to(r, 0, 3), from(v, 0), from(c, 0) | negative, end}), modifier},
        {"a matrix that writes its first row", words({vs2, dcl, position, to(v, 0), m4x4, to(r, 1), from(v, 0), from(r, 1), end}), own},
        {"a matrix that writes its last row", words({vs2, dcl, position, to(v, 0), m4x4, to(r, 4), from(v, 0), from(r, 1), end}), own},
        {"a matrix behind the last temporary", words({vs2, dcl, position, to(v, 0), m4x4, to(oPos, 0), from(v, 0), from(r, 10), end}), matrix},
        {"a scaled bump read", words({ps11, 0x42U, to(t, 0), 0x43U, to(t, 1) | times4, from(t, 0), 1U, to(r, 0), from(t, 1), end}), scale, true},
        {"a scaled texture read", words({ps11, 0x42U, to(t, 0) | times4, 1U, to(r, 0), from(t, 0), end}), scale, true},
        {"a scaled texture read of version 1.4", words({ps14, 0x42U, to(r, 0) | times4, from(t, 0), 1U, to(r, 0), from(r, 0), end}), scale, true},
        {"a read through a changed register", words({ps11, 0x42U, to(t, 0), 0x45U, to(t, 1), from(t, 0) | signed_scale, 1U, to(r, 0), from(t, 1), end}), modifier, true},
        {"a scale in version 2", words({ps2, mov, to(r, 0) | times4, from(c, 0), mov, to(oC, 0), from(r, 0), end}), scale},
        {"a limited address", words({vs2, mova, to(a, 0, 1) | saturated, from(c, 0), mov, to(oPos, 0), from(c, 0), end}), result},
        {"an instruction of another version", words({ps2, texldl, to(r, 0), from(c, 0), from(s, 0), end}), instruction, true},
        {"operands without their mark", words({ps11, 0x43U, 0x32000000U, 0U, end}), token_form, true},
        {"a word count that does not match", words({ps2, 0x03000001U, to(oC, 0), from(c, 0), from(c, 1), end}), length},
        {"an unknown comparison", words({ps3, dcl, texcoord, to(v, 0), 0x0307005eU, to(p, 0), from(v, 0), from(v, 0), mov, to(oC, 0), from(c, 0), end}), controls},
        {"a constant as a destination", words({ps2, mov, to(c, 0), from(c, 1), end}), destination},
        {"an input as a destination", words({vs2, dcl, position, to(v, 0), mov, to(v, 0), from(c, 1), end}), destination},
        {"a divided coordinate in arithmetic", words({ps14, 0x40U, to(r, 0, 7), from(t, 0), 1U, to(r, 0), from(r, 0) | by_w, end}), modifier},
        {"coordinates out of order in version 2", words({ps2, dcl, position, to(t, 0), dcl, texture_2d, to(s, 0), tex, to(r, 0), one(t, 0), from(s, 0),
            mov, to(oC, 0), from(r, 0), end}), coordinates},
        {"a reciprocal of four parts", words({ps2, rcp, to(r, 0), from(c, 0), mov, to(oC, 0), from(r, 0), end}), swizzle},
        {"a cross product into its own source", words({ps3, mov, to(r, 0), from(c, 0), crs, to(r, 0, 7), from(r, 0), from(c, 1), mov, to(oC, 0), from(r, 0), end}), source},
        {"a block without an end", words({vs2, if_true, from(b, 0), mov, to(oPos, 0), from(c, 0), end}), block, true},
        {"an end without a block", words({vs2, mov, to(oPos, 0), from(c, 0), endif, end}), block, true},
        {"two other branches", words({vs2, if_true, from(b, 0), otherwise, otherwise, endif, mov, to(oPos, 0), from(c, 0), end}), block, true},
        {"a break outside a loop", words({ps3, break_now, mov, to(oC, 0), from(c, 0), end}), "break outside", true},
        {"a branch on a number", words({vs2, if_true, from(c, 0), endif, mov, to(oPos, 0), from(c, 0), end}), condition},
        {"a predicate that nothing wrote", words({ps3, mov | 0x11000000U, to(oC, 0), from(p, 0), from(c, 0), end}), "may not be predicated"},
        {"two colours as a pair", words({ps11, 1U, to(r, 0, 7), from(c, 0), 1U | paired, to(r, 1, 7), from(c, 0), end}), pair},
    };
}
void register_rules() {
    Runtime runtime;
    CompilerSession session(std::move(runtime));
    for (const auto& item : register_cases()) {
        const auto program = eawr::assets::read_shader_program(item.code);
        check(bool(program), (std::string(item.label) + ": framing").c_str()); // the framing itself is right
        const auto result = prepare_stage(session, program.value(), options());
        check(!result.request && result.diagnostics.size() == 1U, item.label);
        const auto& diagnostic = result.diagnostics.front();
        if (item.refusal)
            check(diagnostic.phase == DiagnosticPhase::stage_input && diagnostic.reason == DiagnosticReason::malformed_stage
                && std::string_view(diagnostic.detail).find(item.refusal) != std::string_view::npos, (std::string(item.label) + ": " + diagnostic.detail).c_str());
        else check(diagnostic.phase == DiagnosticPhase::package_load, item.label); // past our own checks, and this session has no package
    }
}
// A declaration names what its register means with a number from 0 to 13; 14 and 15 fit into the word, but mean nothing. The library
// looks the name up without a limit, so these programs must never reach it. They are therefore not part of register_cases(), which
// library_register_rules() hands to the library itself. Two checks of ours stand in front of it, and each has to refuse them alone.
// This session has no package: a program that passes our checks ends at package_load, the first step that needs the library.
void declaration_usages() {
    using namespace tokens;
    Runtime runtime;
    CompilerSession session(std::move(runtime));
    const auto refused_by_registers = [](const std::vector<std::byte>& code) {
        try { detail::check_registers(code); return false; }
        catch (const detail::Failure& failure) { return std::string_view(failure.detail).find("declaration is not on the list") != std::string_view::npos; }
    };
    const auto program_with = [](std::uint32_t kind, std::uint32_t usage) {
        const auto meaning = 0x80000000U | usage;
        switch (kind) {
        case 0U: return words({vs2, dcl, meaning, to(v, 0), mov, to(oPos, 0), from(v, 0), end});
        case 1U: return words({vs3, dcl, position, to(o, 0), dcl, meaning, to(v, 0), mov, to(o, 0), from(v, 0), end});
        case 2U: return words({vs3, dcl, position, to(o, 0), dcl, meaning, to(o, 1), mov, to(o, 0), from(c, 0), mov, to(o, 1), from(c, 0), end});
        default: return words({ps3, dcl, meaning, to(v, 0), mov, to(oC, 0), from(v, 0), end});
        }
    };
    for (std::uint32_t kind = 0U; kind < 4U; ++kind) {
        const auto label = std::array{"version 2 vertex input", "vertex input", "vertex output", "pixel input"}[kind];
        const auto known = program_with(kind, 13U);
        const auto program = eawr::assets::read_shader_program(known);
        check(bool(program) && !refused_by_registers(known), label);
        const auto accepted = prepare_stage(session, program.value(), options());
        check(accepted.diagnostics.size() == 1U && accepted.diagnostics.front().phase == DiagnosticPhase::package_load, label);
        for (std::uint32_t usage = 14U; usage <= 15U; ++usage) {
            const auto code = program_with(kind, usage);
            check(!eawr::assets::read_shader_program(code), label); // the reader of the program
            check(refused_by_registers(code), label);               // the check of its registers
            auto unread = program.value();                          // a program that did not come from the reader
            unread.bytes = code;
            const auto refused = prepare_stage(session, unread, options());
            check(!refused.request, label);
            expect_error(refused.diagnostics, DiagnosticPhase::stage_input, DiagnosticReason::malformed_stage);
        }
    }
}
// The library itself, without our check in front of it: it takes what is valid and refuses the rest.
void library_register_rules(const std::filesystem::path& package) {
    Runtime runtime;
    check(runtime.open(package) == Status::ready, runtime.diagnostic().c_str());
    CompilerSession session(std::move(runtime));
    for (const auto& item : register_cases()) {
        const auto program = eawr::assets::read_shader_program(item.code);
        check(bool(program), item.label);
        bool accepted = true;
        try { static_cast<void>(detail::scan(StageSessionAccess::get(session), program.value())); }
        catch (const detail::Failure&) { accepted = false; }
        if (!item.refusal) check(accepted && translate_stage(session, program.value(), options()).artifact.has_value(), item.label);
        else if (item.library) check(!accepted, item.label);
    }
    // A long comment is read like a short one, however often.
    std::vector<std::uint32_t> code{0xffff0200U, 0x0100fffeU};
    code.insert(code.end(), 256U, 0xfffefdfcU);
    code.insert(code.end(), {0x02000001U, 0x800f0800U, 0xa0e40000U, 0xffffU});
    const auto bytes = std::as_bytes(std::span(code));
    const auto commented = eawr::assets::read_shader_program(bytes);
    check(bool(commented), "a long comment is framed");
    for (int n = 0; n < 65; ++n) check(prepare_stage(session, commented.value(), options()).request.has_value(), "a long comment changes nothing");
}
void association_refusals() {
    StageReflection reflection;
    ReflectedInterface leaf;
    leaf.direction = InterfaceDirection::input; leaf.location = 7U; leaf.emitted_name = "deliberately_unrelated";
    leaf.declared_component_mask = 15U;
    reflection.interfaces.push_back(leaf);
    detail::Scan scan;
    scan.input.push_back({"POSITION", 0U, 7U, 15U, 15U, 0U});
    const auto available = [&]() { return reflection.interfaces[0U].source.availability == AssociationAvailability::public_backend_metadata; };
    detail::associate_interfaces(reflection, scan);
    check(available(), "unique full-register signature associates");
    scan.input.push_back(scan.input.front());
    detail::associate_interfaces(reflection, scan);
    check(!available(), "duplicate signatures remain unavailable");
    scan.input.pop_back(); scan.input[0U].semantic = "INVENTED";
    detail::associate_interfaces(reflection, scan);
    check(!available(), "unknown signature semantics remain unavailable");
    scan.input[0U].semantic = "POSITION"; scan.input[0U].mask = 3U;
    detail::associate_interfaces(reflection, scan);
    check(!available(), "mismatched component mask remains unavailable");
    scan.input[0U].mask = 15U; reflection.interfaces[0U].component = 1U;
    detail::associate_interfaces(reflection, scan);
    check(!available(), "packed component leaf remains unavailable");
    reflection.interfaces[0U].component.reset(); scan.input[0U].sysval = 1U;
    detail::associate_interfaces(reflection, scan);
    check(!available(), "system semantic is not treated as a generic input");
    scan.input.clear();
    detail::associate_interfaces(reflection, scan);
    check(!available(), "missing signature remains unavailable");
    scan.output.push_back({"COLOR", 1U, 7U, 15U, 15U, 0U});
    detail::associate_interfaces(reflection, scan);
    check(!available(), "output signature cannot associate an input leaf");
    reflection.interfaces[0U].direction = InterfaceDirection::output;
    detail::associate_interfaces(reflection, scan);
    check(available() && reflection.interfaces[0U].source.semantic->index == 1U,
        "output direction uses its own signature table");
    scan.output[0U].used_mask = 31U;
    detail::associate_interfaces(reflection, scan);
    check(!available(), "used components outside the declaration remain unavailable");
    scan.output[0U].used_mask = 15U; reflection.interfaces[0U].member_path.push_back(0U);
    detail::associate_interfaces(reflection, scan);
    check(!available(), "nested interface member remains unavailable");
    reflection.interfaces[0U].member_path.clear(); reflection.interfaces[0U].index = 1U;
    detail::associate_interfaces(reflection, scan);
    check(!available(), "indexed interface leaf remains unavailable");
}
void measured_associations(CompilerSession& session) {
    // Invented SM3 controls permute register, semantic and declaration index
    // independently. All values are consumed so optimizer removal cannot
    // manufacture a successful association from an absent port.
    struct Control { std::uint32_t reg, usage, index; };
    constexpr Control controls[]{{7U, 0U, 0U}, {2U, 3U, 0U}, {11U, 5U, 2U}, {5U, 10U, 1U}};
    for (const auto& control : controls) {
        const auto input = 0x900f0000U | control.reg;
        const auto source = 0x90e40000U | control.reg;
        const auto code = words({0xfffe0300U,
            0x0200001fU, 0x80000000U | (control.index << 16U) | control.usage, input,
            0x0200001fU, 0x80000000U, 0xe00f0000U,
            0x02000001U, 0xe00f0000U, source, 0xffffU});
        const auto program = eawr::assets::read_shader_program(code);
        check(bool(program), "association control has valid P1 bytecode framing");
        detail::Scan scan;
        static_cast<void>(detail::prepare(StageSessionAccess::get(session), program.value(), options(), &scan));
        auto result = translate_stage(session, program.value(), options());
        if (!result.artifact) throw std::runtime_error(result.diagnostics[0U].detail);
        const auto found = std::find_if(result.artifact->reflection.interfaces.begin(), result.artifact->reflection.interfaces.end(),
            [](const auto& item) { return item.direction == InterfaceDirection::input && !item.builtin; });
        check(found != result.artifact->reflection.interfaces.end(), "measured input survives compilation");
        check(scan.input.size() == 1U && scan.input[0U].index == control.reg
            && found->location == control.reg && found->source.semantic
            && found->source.semantic->usage == control.usage && found->source.semantic->index == control.index
            && found->source.declared_component_mask == 15U,
            "public signature register/location and source semantic agree for permuted SM3 controls");
        std::cout << "association register=" << control.reg << " usage=" << control.usage
            << " semantic_index=" << control.index << " reflected_location=" << *found->location << " mask=15\n";
    }
}
int forced_compile_status{};
int fail_compile(const abi::Compile*, abi::Code*, char**) { return forced_compile_status; }
void compiler_statuses(CompilerSession& session) {
    auto& api = StageSessionAccess::get(session).api;
    const auto original = api.vkd3d_shader_compile;
    struct Restore {
        decltype(api.vkd3d_shader_compile)& target;
        decltype(api.vkd3d_shader_compile) value;
        ~Restore() { target = value; }
    } restore{api.vkd3d_shader_compile, original};
    api.vkd3d_shader_compile = fail_compile;
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes);
    check(bool(program), "compiler status control has valid framing");
    for (const auto status : {-4, -2, -1, -3, -5, -999, 1}) {
        forced_compile_status = status;
        const auto result = translate_stage(session, program.value(), options());
        check(!result.artifact, "a nonzero public compiler status never admits an artifact");
        expect_error(result.diagnostics, DiagnosticPhase::stage_compile,
            status == -4 ? DiagnosticReason::invalid_shader : DiagnosticReason::compiler_failure);
    }
}
void real(const std::filesystem::path &path) {
    StageArtifact retained;
    // A constant as a destination: the library itself fails late, our own check would refuse it first.
    const auto library_failure =
        words({0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000, 0x02000001,
               0xa00f0000, 0x90e40000, 0xffff});
    // expp: our own check and the library's scan accept it, its translation does not know the instruction.
    const auto late_failure =
        words({0xfffe0101, 0x1f, 0x80000000, 0x900f0000, 0x4e,
               0x800f0000, 0x90000000, 0xffff});
    {
        Runtime runtime;
        check(runtime.open(path) == Status::ready,
              runtime.diagnostic().c_str());
        abi::Api api;
        api.vkd3d_shader_compile =
            std::bit_cast<decltype(api.vkd3d_shader_compile)>(
                runtime.public_export(Backend::vkd3d, "vkd3d_shader_compile"));
        api.vkd3d_shader_free_shader_code =
            std::bit_cast<decltype(api.vkd3d_shader_free_shader_code)>(
                runtime.public_export(Backend::vkd3d,
                                      "vkd3d_shader_free_shader_code"));
        api.vkd3d_shader_free_messages =
            std::bit_cast<decltype(api.vkd3d_shader_free_messages)>(
                runtime.public_export(Backend::vkd3d,
                                      "vkd3d_shader_free_messages"));
        check(api.vkd3d_shader_compile && api.vkd3d_shader_free_shader_code &&
                  api.vkd3d_shader_free_messages,
              "native failure regression C exports");
        const auto valid = vertex();
        const abi::Option api21{4, 21};
        for (unsigned cycle = 0; cycle < 8U; ++cycle) {
            for (const bool nondefault : {false, true}) {
                const auto &source = nondefault ? valid : library_failure;
                abi::Compile info;
                info.source = {source.data(), source.size()};
                info.options = nondefault ? &api21 : nullptr;
                info.option_count = nondefault ? 1U : 0U;
                // Exercise the exact RAII owner used by translate_stage. API21
                // is only a negative ABI control; production options remain
                // fixed at API1.0.
                detail::CompileOutput output{api, info};
                check(output.result < 0 && output.code.data && output.messages,
                      "late failure has non-owned stale code fields and owned "
                      "messages");
            }
        }
    }
    const std::vector<std::vector<std::byte>> controls{
        vertex(),
        words({0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000, 0x03000002,
               0x800f0000, 0x90e40000, 0xa0e40000, 0x03000002,
               0xc00f0000, 0x80e40000, 0xa0e40001, 0xffff}),
        words({0xffff0200, 0x0200001f, 0x80000000, 0xb00f0000, 0x0200001f,
               0x90000000, 0xa00f0800, 0x03000042, 0x800f0000, 0xb0e40000,
               0xa0e40800, 0x02000001, 0x800f0800, 0x80e40000, 0xffff})};
    for (std::size_t i = 0; i < controls.size(); ++i) {
        Runtime runtime;
        check(runtime.open(path) == Status::ready,
              runtime.diagnostic().c_str());
        check(!runtime.verified_lock_sha256().empty(),
              "verified package attested");
        CompilerSession session(std::move(runtime));
        if (i == 0U) {
            measured_associations(session);
            compiler_statuses(session);
            const auto invalid_program =
                eawr::assets::read_shader_program(late_failure);
            check(bool(invalid_program),
                  "late semantic failure has valid P1 framing");
            for (unsigned cycle = 0; cycle < 8U; ++cycle) {
                const auto failed = translate_stage(
                    session, invalid_program.value(), options());
                check(!failed.artifact,
                      "late public translation failure refuses");
                expect_error(failed.diagnostics, DiagnosticPhase::stage_compile,
                             DiagnosticReason::invalid_shader);
            }
        }
        const auto program = eawr::assets::read_shader_program(controls[i]);
        check(bool(program), "real fixture P1 framing");
        auto prepared = prepare_stage(session, program.value(), options());
        if (!prepared.request)
            throw std::runtime_error(prepared.diagnostics[0].detail);
        auto translated = translate_stage(session, program.value(),
                                          prepared.request->resolved_options);
        if (!translated.artifact)
            throw std::runtime_error(translated.diagnostics[0].detail);
        if (i == 0U) {
            const auto& interfaces = translated.artifact->reflection.interfaces;
            const auto associated = std::find_if(interfaces.begin(), interfaces.end(), [](const auto& leaf) {
                return leaf.direction == InterfaceDirection::input && !leaf.builtin;
            });
            check(associated != interfaces.end() && associated->location == 0U && associated->source.semantic
                && associated->source.semantic->usage == 0U && associated->source.semantic->index == 0U,
                "pinned POSITION input association is measured through public scan and Cross reflection");
        }
        auto envelope = encode_stage_result(*translated.artifact);
        check(envelope.bytes.has_value(), "real complete envelope");
        auto decoded = decode_stage_result(*envelope.bytes, *prepared.request);
        check(decoded.artifact.has_value(),
              "real artifact validates against prelookup snapshot");
        const auto asked = request_stage(session, program.value(), options());
        check(asked.request && asked.request->resolved_options.bindings.empty() &&
                  asked.request->expected_identity.input_stage_sha256 ==
                      prepared.request->expected_identity.input_stage_sha256,
              "a request without a scan names the same stage and no bindings");
        const auto reused = reuse_stage_result(*envelope.bytes, *asked.request);
        check(reused.artifact &&
                  encode_stage_result(*reused.artifact).bytes == envelope.bytes,
              "a real result is reused without a scan and stays the same bytes");
        const auto direct = translate_stage(session, program.value(), options());
        check(direct.artifact &&
                  encode_stage_result(*direct.artifact).bytes == envelope.bytes,
              "translating the options asked for gives the same bytes as the "
              "resolved ones");
        check(!decoded.artifact->reflection.interfaces.empty(),
              "real typed interfaces");
          if (i == 1U) {
            check(
                std::any_of(decoded.artifact->reflection.resources.begin(),
                            decoded.artifact->reflection.resources.end(),
                            [](const auto &r) {
                                return r.source_register &&
                                       r.source_register->kind ==
                                           RegisterKind::float_constant_bank &&
                                       r.source_register->index == 0U;
                            }),
                  "float bank is a bank, not cN");
              const auto lowered = shader_lowering::lower_stage(decoded.artifact->glsl, shader_lowering::Stage::vertex);
              // Identify this fixture's unique public SPIR-V Block type and
              // its explicit Offset decorations, independently of any names.
              std::set<std::uint32_t> blocks;
              std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> offsets;
              bool framing = true;
              const auto& spirv_words = decoded.artifact->spirv;
              for (std::size_t at = 5U; at < spirv_words.size();) {
                  const auto size = spirv_words[at] >> 16U, opcode = spirv_words[at] & 0xffffU;
                  if (!size || size > spirv_words.size() - at) { framing = false; break; }
                  if (opcode == 71U && size >= 3U && spirv_words[at + 2U] == 2U) blocks.insert(spirv_words[at + 1U]);
                  if (opcode == 72U && size >= 5U && spirv_words[at + 3U] == 35U)
                      offsets.emplace(std::pair{spirv_words[at + 1U], spirv_words[at + 2U]}, spirv_words[at + 4U]);
                  at += size;
              }
              bool all_associated = framing && blocks.size() == 1U;
              std::size_t used{};
              if (lowered) for (const auto& uniform : lowered.value().uniforms) {
                  if (uniform.read_mask == 0U) continue;
                  ++used;
                  std::size_t matches{};
                  for (const auto& resource : decoded.artifact->reflection.resources) {
                      if (resource.emitted_name != uniform.source_name
                          || resource.kind != ResourceKind::uniform_buffer
                          || resource.type >= decoded.artifact->reflection.types.size() || blocks.size() != 1U) continue;
                      const auto& block = decoded.artifact->reflection.types[resource.type];
                      for (std::size_t member = 0U; member < block.members.size(); ++member) {
                          const auto& value = block.members[member];
                          const auto index = static_cast<std::uint32_t>(member);
                          const auto expected = "eawr_block_" + std::to_string(*blocks.begin()) + "_member_" + std::to_string(index);
                          const auto offset = offsets.find({*blocks.begin(), index});
                          if (value.name == expected && uniform.member_name == expected && value.byte_offset
                              && offset != offsets.end() && *value.byte_offset == offset->second) ++matches;
                      }
                  }
                  if (matches != 1U) all_associated = false;
              }
              check(lowered && used >= 2U && all_associated,
                  "every used bank uniform has its exact assigned public name and SPIR-V Offset in typed reflection");
          }
        if (i == 2U)
            check(!decoded.artifact->reflection.combined_samplers.empty(),
                  "texture/sampler relationships retained");
        if (i == 2U)
            for (const auto& relation : decoded.artifact->reflection.combined_samplers) {
                // The synthesized combined variable is reflected under the name the GLSL declares it with.
                const auto& combined = decoded.artifact->reflection.resources[relation.combined];
                check(!combined.emitted_name.empty()
                          && decoded.artifact->glsl.find("uniform sampler2D " + combined.emitted_name + ";") != std::string::npos,
                      "a combined sampler resource carries the name its GLSL declaration uses");
            }
        const auto d = summarize_dialect(decoded.artifact->glsl);
        std::cout << "dialect control=" << i
                  << " package="
                     "913a7c12268954cd4aa184d7b1c55fab3719cc6512764c0bd890532f3"
                     "52573f3"
                  << " options="
                  << eawr::core::sha256_hex(
                         {reinterpret_cast<const std::uint8_t *>(
                              decoded.artifact->options_manifest.data()),
                          decoded.artifact->options_manifest.size()})
                  << " version330core=" << d.version_330_core_only
                  << " extension=" << d.extension_directive
                  << " blocks=" << d.uniform_blocks
                  << " structures=" << d.structure_declarations
                  << " members=" << d.member_declarations
                  << " functions=" << d.function_definitions
                  << " conditionals=" << d.conditionals << " loops=" << d.loops
                  << " directives=";
        for (const auto &kind : d.directive_kinds)
            std::cout << kind << ',';
        std::cout << '\n';
        auto invalid = options();
        invalid.variants.push_back(VariantToken::fixup_clip_depth);
        const auto refused = prepare_stage(session, program.value(), invalid);
        check(!refused.request && refused.diagnostics[0].reason ==
                                      DiagnosticReason::unsupported_option,
              "conflicting variants refused");
        retained = std::move(*decoded.artifact);
    }
    {
        // S-40: an invented vertex program of a logarithm, a reciprocal, a reciprocal root and a product. Whatever the pinned
        // backend writes for them, the lowered function calls the defined forms only.
        Runtime runtime;
        check(runtime.open(path) == Status::ready, runtime.diagnostic().c_str());
        CompilerSession session(std::move(runtime));
        const auto bytes = words({0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000,
            0x0200000f, 0x80010000, 0x90000000,              // logarithm of x
            0x02000006, 0x80020000, 0x90550000,              // reciprocal of y
            0x02000007, 0x80040000, 0x90aa0000,              // reciprocal root of z
            0x03000005, 0x80080000, 0x80000000, 0x80550000,  // product of the first two
            0x02000001, 0xc00f0000, 0x80e40000, 0xffff});
        const auto program = eawr::assets::read_shader_program(bytes);
        check(bool(program), "arithmetic fixture framing");
        const auto prepared = prepare_stage(session, program.value(), options());
        check(prepared.request.has_value(), "arithmetic fixture prepares");
        const auto translated = translate_stage(session, program.value(), prepared.request->resolved_options);
        check(translated.artifact.has_value(), "arithmetic fixture translates");
        const auto lowered = shader_lowering::lower_stage(translated.artifact->glsl, shader_lowering::Stage::vertex);
        check(bool(lowered), "arithmetic fixture lowers");
        const auto& source = lowered.value().function_source;
        for (const auto* name : {"eawr_log1(", "eawr_rcp1(", "eawr_rsq1(", "eawr_mul1("})
            check(source.find(name) != std::string::npos, name);
        for (const auto* raw : {"log2(", "inversesqrt(", "1.0 / "})
            check(source.find(raw) == std::string::npos, raw);
    }    check(!retained.glsl.empty() && bool(view_stage_program(retained)),
          "owned output survives all sessions and DLL contexts");
    std::cout
        << "real pinned stage translation: vertex, constant-bank, textured "
           "pixel, typed reflection and independent owned lifetimes passed\n";
}
} // namespace
int main(int argc, char **argv) {
    try {
        association_refusals();
        if (argc == 2 && std::string_view(argv[1]) == "--package-env") {
#ifdef _WIN32
            std::wstring path(32768, L'\0');
            const auto length = GetEnvironmentVariableW(
                L"EAWR_SHADER_RUNTIME_TEST_PACKAGE", path.data(),
                static_cast<DWORD>(path.size()));
            if (!length) {
                std::cout << "optional shader stage package absent\n";
                return 77;
            }
            check(length < path.size(), "package environment path too long");
            path.resize(length);
            real(path);
            library_register_rules(path);
#else
            const auto *path = std::getenv("EAWR_SHADER_RUNTIME_TEST_PACKAGE");
            if (!path || !*path) {
                std::cout << "optional shader stage package absent\n";
                return 77;
            }
            real(path);
            library_register_rules(path);
#endif
        } else {
            codec();
            reuse();
            register_rules();
            declaration_usages();
        }
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
