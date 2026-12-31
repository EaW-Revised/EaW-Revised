#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_bone_palette.hpp"
#include "eawr/core/sha256.hpp"

#include <algorithm>
#include <array>

namespace eawr::presentation::shader_material {
struct MemoryBudget final { std::atomic<std::size_t> bytes{}; };
namespace {
namespace activation = shader_activation;
namespace runtime = shader_runtime;
namespace report = shader_report;
struct Prepared final : activation::Artifact {
    std::vector<std::pair<activation::Variant, Program>> programs;
};
struct Charge final {
    std::shared_ptr<MemoryBudget> budget;
    std::size_t bytes{};
    ~Charge() { budget->bytes.fetch_sub(bytes); }
};
activation::Diagnostic issue(report::FailureStage stage, report::Reason reason) {
    return {stage, reason, report::Severity::error};
}
std::string hex(const runtime::Digest& value) {
    constexpr char alphabet[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : value) {
        const auto n = std::to_integer<unsigned>(byte); result += alphabet[n >> 4U]; result += alphabet[n & 15U];
    }
    return result;
}
shader_cache::Key key(std::string_view domain, std::string_view base, std::string_view extra) {
    // Every variable component has an explicit length; names cannot alias
    // stage/profile boundaries. The outer key binds the freshly frozen input.
    const auto text = std::string(domain) + ":" + std::to_string(base.size()) + ":" + std::string(base)
        + ":" + std::to_string(extra.size()) + ":" + std::string(extra);
    return {core::sha256_hex({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()})};
}
std::size_t stage_bytes(const runtime::StageArtifact& artifact) {
    const auto& reflection = artifact.reflection;
    std::size_t bytes = sizeof(artifact) + artifact.glsl.capacity() + artifact.compiled_stage.capacity()
        + artifact.spirv.capacity() * sizeof(std::uint32_t) + artifact.options_manifest.capacity()
        + artifact.identity.selected_variants.capacity() * sizeof(runtime::VariantToken)
        + artifact.identity.compiler.capabilities.capacity() * sizeof(runtime::CapabilityToken)
        + reflection.types.capacity() * sizeof(runtime::ReflectedType)
        + reflection.resources.capacity() * sizeof(runtime::ReflectedResource)
        + reflection.interfaces.capacity() * sizeof(runtime::ReflectedInterface)
        + reflection.combined_samplers.capacity() * sizeof(runtime::CombinedSampler);
    for (const auto& type : reflection.types) {
        bytes += type.array_dimensions.capacity() * sizeof(runtime::ArrayDimension) + type.members.capacity() * sizeof(runtime::TypeMember);
        for (const auto& member : type.members) bytes += member.name.capacity();
    }
    for (const auto& resource : reflection.resources) bytes += resource.source_name.capacity() + resource.emitted_name.capacity();
    for (const auto& port : reflection.interfaces) {
        bytes += port.source_name.capacity() + port.emitted_name.capacity() + port.member_path.capacity() * sizeof(std::uint32_t);
        if (port.source.semantic) bytes += port.source.semantic->name.capacity();
    }
    return bytes;
}
runtime::StageOptions options() {
    runtime::StageOptions result;
    result.required_capabilities = {runtime::CapabilityToken::d3d_bytecode_to_spirv,
        runtime::CapabilityToken::spirv_to_glsl_330, runtime::CapabilityToken::typed_resource_reflection,
        runtime::CapabilityToken::typed_interface_reflection, runtime::CapabilityToken::combined_sampler_relationships};
    result.variants = {runtime::VariantToken::desktop_glsl_330, runtime::VariantToken::preserve_clip_depth,
        runtime::VariantToken::preserve_vertex_y, runtime::VariantToken::uniform_blocks,
        runtime::VariantToken::combine_image_samplers};
    return result;
}
activation::Diagnostic stage_issue(const runtime::StageResult& result) {
    if (result.diagnostics.empty()) return issue(report::FailureStage::backend_translate, report::Reason::backend_failure);
    const auto& diagnostic = result.diagnostics.front();
    const auto where = diagnostic.phase == runtime::DiagnosticPhase::package_load ? report::FailureStage::package_load
        : diagnostic.phase == runtime::DiagnosticPhase::stage_input ? report::FailureStage::stage_input
        : diagnostic.phase == runtime::DiagnosticPhase::descriptor_scan ? report::FailureStage::descriptor_scan
        : diagnostic.phase == runtime::DiagnosticPhase::stage_compile ? report::FailureStage::stage_compile
        : diagnostic.phase == runtime::DiagnosticPhase::reflection ? report::FailureStage::reflection
        : diagnostic.phase == runtime::DiagnosticPhase::cache_read ? report::FailureStage::cache_read : report::FailureStage::backend_translate;
    report::Reason reason = report::Reason::backend_failure;
    switch (diagnostic.reason) {
    case runtime::DiagnosticReason::dependency_unavailable: reason = report::Reason::dependency_unavailable; break;
    case runtime::DiagnosticReason::dependency_integrity: reason = report::Reason::dependency_integrity; break;
    case runtime::DiagnosticReason::dependency_abi: reason = report::Reason::dependency_abi; break;
    case runtime::DiagnosticReason::unsupported_profile: reason = report::Reason::unsupported_profile; break;
    case runtime::DiagnosticReason::unsupported_interface: reason = report::Reason::unsupported_interface; break;
    case runtime::DiagnosticReason::unsupported_resource: reason = report::Reason::unsupported_resource; break;
    case runtime::DiagnosticReason::unsupported_option: reason = report::Reason::unsupported_option; break;
    case runtime::DiagnosticReason::malformed_stage: reason = report::Reason::malformed_stage; break;
    case runtime::DiagnosticReason::invalid_shader:
    case runtime::DiagnosticReason::compiler_failure: reason = report::Reason::compile_failure; break;
    case runtime::DiagnosticReason::reflection_failure: reason = report::Reason::reflection_failure; break;
    case runtime::DiagnosticReason::invalid_cached_result: reason = report::Reason::cache_failure; break;
    case runtime::DiagnosticReason::budget_exceeded: reason = report::Reason::budget_exceeded; break;
    case runtime::DiagnosticReason::cancelled: reason = report::Reason::cancelled; break;
    case runtime::DiagnosticReason::translator_stopped: reason = report::Reason::translator_stopped; break;
    case runtime::DiagnosticReason::backend_failure: break;
    }
    return issue(where, reason);
}
// The refusals that depend on nothing but the stage bytes, the options, the package and our own checks: every start would come
// to the same answer. The version of the checks is in the key, so a build that supports more asks again. Budgets, cancellation,
// a missing package and an unknown library status are not among them and are tried again.
// Each has one canonical text, with no compiler text or variable field in it; another reason needs a new schema and key domain.
constexpr std::array refusal_phases{std::pair{runtime::DiagnosticPhase::descriptor_scan, std::string_view{"descriptor_scan"}},
    std::pair{runtime::DiagnosticPhase::stage_compile, std::string_view{"stage_compile"}},
    std::pair{runtime::DiagnosticPhase::backend_translate, std::string_view{"backend_translate"}},
    std::pair{runtime::DiagnosticPhase::reflection, std::string_view{"reflection"}}};
constexpr std::array refusal_reasons{std::pair{runtime::DiagnosticReason::invalid_shader, std::string_view{"invalid_shader"}},
    std::pair{runtime::DiagnosticReason::unsupported_resource, std::string_view{"unsupported_resource"}},
    std::pair{runtime::DiagnosticReason::unsupported_interface, std::string_view{"unsupported_interface"}},
    std::pair{runtime::DiagnosticReason::unsupported_option, std::string_view{"unsupported_option"}}};
std::string refusal_text(std::string_view phase, std::string_view reason) {
    return "eawr-stage-refusal/2:" + std::string(phase) + ":" + std::string(reason) + ":error";
}
std::optional<std::string> refusal_payload(const runtime::StageResult& result) {
    if (result.artifact || result.diagnostics.size() != 1U) return {};
    const auto& diagnostic = result.diagnostics.front();
    if (diagnostic.severity != runtime::Severity::error || diagnostic.location) return {};
    for (const auto& [phase, phase_name] : refusal_phases) for (const auto& [reason, reason_name] : refusal_reasons)
        if (diagnostic.phase == phase && diagnostic.reason == reason) return refusal_text(phase_name, reason_name);
    return {};
}
std::optional<runtime::StageDiagnostic> stored_refusal(std::span<const std::uint8_t> bytes) {
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    for (const auto& [phase, phase_name] : refusal_phases) for (const auto& [reason, reason_name] : refusal_reasons)
        if (text == refusal_text(phase_name, reason_name))
            return runtime::StageDiagnostic{phase, reason, runtime::Severity::error, {}, "stored refusal of this stage"};
    return {};
}
bool validate_refusal(std::span<const std::uint8_t> bytes) { return stored_refusal(bytes).has_value(); }
} // namespace
shader_cache::Identity stored_stage_identity(const runtime::CompilerIdentity& compiler, std::string platform) {
    shader_cache::Identity result;
    result.package_sha256 = hex(compiler.package_lock_sha256);
    result.compiler_abi = hex(compiler.public_c_abi.manifest_sha256);
    result.capability_manifest = hex(compiler.capability_manifest_sha256);
    // Outer activation policy; each stage additionally keys its own bytes and the
    // options asked for in Compiler::stage.
    constexpr std::string_view options = "desktop330/preserve-depth/preserve-y/blocks/combine/1";
    result.options_manifest_sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(options.data()), options.size()});
    result.result_schema_version = compiler.result_schema_version;
    result.options_manifest_version = compiler.options_manifest_version;
    result.resolver_policy = "effective-vfs/1";
    result.translator = "public-p2b/1";
    result.binding_policy = "p3/1"; result.state_policy = "opaque-canonical/1";
    result.admission_policy = "godot-offscreen-two-layout/1";
    result.shader_abi = "spatial-instance-registers/1"; result.language = "godot-spatial";
    result.platform = std::move(platform);
    result.architecture = sizeof(void*) == 8U ? "64" : "32";
    for (const auto capability : compiler.capabilities) result.capabilities.push_back(static_cast<std::uint16_t>(capability));
    result.variants = {1U, 10U, 20U, 30U, 41U};
    return result;
}
shader_cache::Key source_stage_cache_key(const shader_cache::Key& input, std::string_view entry,
    std::string_view profile, const runtime::CompilerIdentity& compiler) {
    return key("material-source-stage/5", input.sha256,
        std::to_string(entry.size()) + ":" + std::string(entry) + ":" + std::string(profile)
        + ":" + std::string(runtime::source_compiler_contract()) + ":"
        + hex(compiler.package_lock_sha256) + hex(compiler.capability_manifest_sha256)
        + hex(compiler.public_c_abi.manifest_sha256) + ":" + std::to_string(compiler.result_schema_version)
        + ":" + std::to_string(compiler.options_manifest_version));
}
Compiler::Compiler(runtime::CompilerSession session, std::shared_ptr<const shader_cache::Cache> cache,
    Prewarm prewarm, shader_techniques::Settings settings, ActivationLimits limits)
    : session_(std::move(session)), cache_(std::move(cache)), prewarm_(std::move(prewarm)), settings_(settings),
      limits_{std::min(limits.stages, ActivationLimits{}.stages), std::min(limits.programs, ActivationLimits{}.programs),
          std::min(limits.prepared, ActivationLimits{}.prepared), std::min(limits.resident, ActivationLimits{}.resident)},
      budget_(std::make_shared<MemoryBudget>()) {}

runtime::StageResult Compiler::stage(const activation::Input& input, const assets::EffectProgram& program,
    const activation::Cancellation& cancellation) {
    if (cancellation.cancelled()) return {{}, {{runtime::DiagnosticPhase::stage_input,
        runtime::DiagnosticReason::cancelled, runtime::Severity::error, {}, {}}}};
    // Nothing up to the lookup calls the library: a stage with a stored answer is neither scanned nor translated.
    const auto requested = runtime::request_stage(session_, program, options());
    if (!requested.request) return {{}, requested.diagnostics};
    const auto& current = *requested.request;
    const auto& compiler = current.expected_identity.compiler;
    const auto identity = hex(current.expected_identity.input_stage_sha256) + hex(current.expected_identity.options_manifest_sha256)
        + hex(compiler.package_lock_sha256) + hex(compiler.capability_manifest_sha256)
        + hex(compiler.public_c_abi.manifest_sha256) + ":" + std::to_string(compiler.result_schema_version)
        + ":" + std::to_string(compiler.options_manifest_version);
    const auto cache_key = input.cache_key ? std::optional{key("material-stage/4", input.cache_key->sha256, identity)} : std::nullopt;
    const auto refusal_key = input.cache_key ? std::optional{key("material-stage-refusal/2", input.cache_key->sha256,
        identity + ":checks=" + std::to_string(runtime::stage_checks(session_)))} : std::nullopt;
    const auto validate = [&](std::span<const std::uint8_t> bytes) {
        return runtime::reuse_stage_result(std::as_bytes(bytes), current).artifact.has_value();
    };
    if (cache_ && cache_key) {
        const auto cached = cache_->lookup(*cache_key, true, validate);
        if (cached.status == shader_cache::Status::hit) {
            auto decoded = runtime::reuse_stage_result(std::as_bytes(std::span(cached.payload)), current);
            if (decoded.artifact) { ++work_.cache_hits; return decoded; }
        }
        const auto refused = cache_->lookup(*refusal_key, true, validate_refusal);
        if (refused.status == shader_cache::Status::hit && !cancellation.cancelled()) {
            if (auto diagnostic = stored_refusal(refused.payload)) {
                ++work_.cache_hits; return {{}, {std::move(*diagnostic)}};
            }
        }
    }
    if (cancellation.cancelled()) return {{}, {{runtime::DiagnosticPhase::stage_input,
        runtime::DiagnosticReason::cancelled, runtime::Severity::error, {}, {}}}};
    ++work_.translations;
    auto translated = runtime::translate_stage(session_, program, current.resolved_options, &cancellation.requested);
    if (translated.artifact && cache_ && cache_key && !cancellation.cancelled()) {
        const auto encoded = runtime::encode_stage_result(*translated.artifact);
        if (!encoded.bytes || cache_->store(*cache_key, true,
            {reinterpret_cast<const std::uint8_t*>(encoded.bytes->data()), encoded.bytes->size()}, validate)
            != shader_cache::Status::stored) ++work_.unsaved;
    } else if (const auto refusal = refusal_payload(translated); refusal && cache_ && refusal_key && !cancellation.cancelled()) {
        if (cache_->store(*refusal_key, true, {reinterpret_cast<const std::uint8_t*>(refusal->data()), refusal->size()},
            validate_refusal) != shader_cache::Status::stored) ++work_.unsaved;
    }
    return translated;
}

activation::Prepared Compiler::prepare(const activation::Input& input, const activation::Cancellation& cancellation) {
    wrapper_refusal_.reset();
    if (cancellation.cancelled()) return {{}, {}, {issue(report::FailureStage::selection, report::Reason::cancelled)}};
    if (input.policy != activation::Policy::allowed) return {{}, {}, {issue(report::FailureStage::selection, report::Reason::opted_out)}};
    // Validate this activation's dependency before either source-stage or
    // backend-stage cache access. Cached bytecode never substitutes for the
    // currently installed and verified compiler package.
    const auto compiler_identity = runtime::compiler_identity(session_);
    if (!compiler_identity)
        return {{}, {}, {issue(report::FailureStage::package_load, report::Reason::dependency_unavailable)}};
    std::optional<shader_source::Effect> source_effect;
    std::optional<assets::EffectView> compiled_effect;
    if (input.form == report::SelectedForm::compiled) {
        auto parsed = assets::read_compiled_effect(input.bytes, {.logical_path = input.logical, .source_id = {}, .layer_id = {}});
        if (!parsed) return {{}, {}, {issue(report::FailureStage::effect_parse, report::Reason::malformed_effect)}};
        compiled_effect = std::move(parsed).value();
    } else if (input.form == report::SelectedForm::source) {
        const auto snapshot = std::dynamic_pointer_cast<const activation::SourceSnapshot>(input.context);
        if (!snapshot || snapshot->source.dependencies.empty() || !snapshot->source.compile_stage)
            return {{}, {}, {issue(report::FailureStage::preprocess, report::Reason::malformed_effect)}};
        std::vector<assets::Source> inputs;
        for (const auto& dependency : snapshot->source.dependencies) inputs.push_back(dependency.source);
        auto graph = shader_source::parse(snapshot->source.expanded, inputs.front(), inputs);
        if (!graph.graph) return {{}, {}, {issue(report::FailureStage::effect_parse, report::Reason::malformed_effect)}};
        auto produced = shader_source::produce(std::move(*graph.graph), [&](std::span<const std::byte> text,
            std::string_view entry, std::string_view profile) {
            if (cancellation.cancelled()) return runtime::SourceCompilation{{}, runtime::SourceDiagnostic{
                runtime::SourcePhase::stage_compile, runtime::SourceFailure::cancelled, {}}};
            const auto cache_key = input.cache_key ? std::optional{source_stage_cache_key(*input.cache_key, entry, profile, *compiler_identity)} : std::nullopt;
            const auto validate = [&](std::span<const std::uint8_t> bytes) {
                if (bytes.size() < 40U) return false;
                const auto program = assets::read_shader_program(std::as_bytes(bytes.subspan(32U)));
                return program && ((program.value().stage == assets::EffectProgramStage::vertex) == profile.starts_with("vs_"));
            };
            if (cache_ && cache_key) {
                auto cached = cache_->lookup(*cache_key, true, validate);
                if (cached.status == shader_cache::Status::hit) {
                    runtime::SourceStage result;
                    std::copy_n(reinterpret_cast<const std::byte*>(cached.payload.data()), 32U, result.manifest_sha256.begin());
                    result.bytecode.assign(reinterpret_cast<const std::byte*>(cached.payload.data()) + 32U,
                        reinterpret_cast<const std::byte*>(cached.payload.data()) + cached.payload.size());
                    result.source = snapshot->source.dependencies.front().source;
                    result.source.stored_size = result.bytecode.size();
                    result.entry = entry; result.profile = profile;
                    ++work_.cache_hits;
                    return runtime::SourceCompilation{std::move(result), {}};
                }
            }
            ++work_.source_compilations;
            auto compiled = snapshot->source.compile_stage(session_, snapshot->source, text, entry, profile, {});
            if (compiled.stage && cache_ && cache_key && !cancellation.cancelled()) {
                std::vector<std::uint8_t> payload;
                for (const auto byte : compiled.stage->manifest_sha256) payload.push_back(std::to_integer<std::uint8_t>(byte));
                for (const auto byte : compiled.stage->bytecode) payload.push_back(std::to_integer<std::uint8_t>(byte));
                if (cache_->store(*cache_key, true, payload, validate) != shader_cache::Status::stored) ++work_.unsaved;
            }
            return compiled;
        });
        if (!produced.effect) {
            const bool profile = produced.diagnostic && produced.diagnostic->compiler
                && produced.diagnostic->compiler->reason == runtime::SourceFailure::unsupported_profile;
            return {{}, {}, {issue(report::FailureStage::stage_compile, cancellation.cancelled() ? report::Reason::cancelled
                : profile ? report::Reason::unsupported_profile : report::Reason::compile_failure)}};
        }
        source_effect = std::move(produced.effect);
    } else return {{}, {}, {issue(report::FailureStage::selection, report::Reason::missing_effect)}};
    const auto& authored = source_effect ? source_effect->view() : *compiled_effect;
    if (authored.techniques.size() > 1024U || authored.programs.size() > 4096U)
        return {{}, {}, {issue(report::FailureStage::technique_admission, report::Reason::budget_exceeded)}};
    // SAC-27: a skinned effect's vertex programs are rewritten for vertices that are already posed. The rest of the effect
    // stays as it is, and the stage cache keys the rewritten bytes.
    const auto format = shader_bone_palette::declared_format(authored);
    if (format == shader_bone_palette::VertexFormat::unknown) {
        if (refusal_log_.size() < 8192U)
            refusal_log_.push_back({input.effect, "EAWR-SHADER-VERTEX-0001", "unknown, conflicting or malformed vertex format"});
        return {{}, {}, {issue(report::FailureStage::technique_admission, report::Reason::unsupported_semantic)}};
    }
    const auto bones = shader_bone_palette::pose_effect(authored);
    const auto posed_effect = shader_bone_palette::posed_view(authored, bones);
    const auto& effect = posed_effect ? *posed_effect : authored;
    if (refusal_log_.size() < 8192U) {
        // Evidence only (the #3824 probe, preshader facts): stage programs of this effect and how many carry a preshader.
        std::size_t with_preshader{};
        for (const auto& program : effect.programs) if (!program.preshaders.empty()) ++with_preshader;
        refusal_log_.push_back({input.effect, "FACT", std::string(source_effect ? "form=source" : "form=compiled")
            + " techniques=" + std::to_string(effect.techniques.size()) + " programs=" + std::to_string(effect.programs.size())
            + " preshader_programs=" + std::to_string(with_preshader)});
    }
    std::vector<std::optional<runtime::StageArtifact>> stages(effect.programs.size());
    std::vector<bool> attempted(effect.programs.size());
    std::vector<std::optional<Program>> programs(effect.techniques.size());
    std::vector<shader_techniques::CandidateValidation> validation(effect.techniques.size());
    std::vector<activation::Diagnostic> diagnostics;
    // SAC-37: the first refusal of each stage and of each technique.
    struct Refused final { activation::Diagnostic diagnostic; std::string detail; };
    std::vector<std::optional<Refused>> refused_stages(effect.programs.size()), refused(effect.techniques.size());
    const auto unsupported = [](std::string detail) {
        return Refused{issue(report::FailureStage::technique_admission, report::Reason::unsupported_technique), std::move(detail)};
    };
    std::size_t retained_stages{}, retained_programs{};
    for (std::size_t t = 0U; t < effect.techniques.size(); ++t) {
        if (cancellation.cancelled()) return {{}, {}, {issue(report::FailureStage::technique_admission, report::Reason::cancelled)}};
        const auto flow = shader_techniques::make_pass_flow(effect, t, {.depth_attachment = true});
        if (!flow) { refused[t] = unsupported(flow.error().message.substr(0U, 256U)); continue; }
        const auto& passes = flow.value().passes;
        // One draw pass, or one draw plus the trailing AlamoCleanup boundary. That boundary draws nothing and only restores
        // render state (the effects that blend reset AlphaBlendEnable there); an admitted material carries its own state in
        // its render mode, so there is no device state left to restore. A cleanup that assigns a texture is not understood.
        const bool trailing_cleanup = flow.value().requires_cleanup_qualification && passes.size() == 2U && passes[1].cleanup
            && passes[1].assignments.texture_states.empty();
        if ((passes.size() != 1U && !trailing_cleanup) || (passes.size() == 1U && flow.value().requires_cleanup_qualification)) {
            refused[t] = unsupported("its cleanup pass does more than restore render states"); continue;
        }
        const auto& pass = passes.front();
        if (!pass.vertex || !pass.pixel || !pass.vertex->descriptor || !pass.pixel->descriptor
            || *pass.vertex->descriptor >= stages.size() || *pass.pixel->descriptor >= stages.size()) {
            refused[t] = unsupported("its pass names no fixed pair of programs"); continue;
        }
        const auto v = *pass.vertex->descriptor, f = *pass.pixel->descriptor;
        for (const auto index : {v, f}) if (!attempted[index]) {
            attempted[index] = true;
            if (const auto& refusal = bones.refused[index]) {
                // Keep the reason on this stage so the chosen technique explains its own failure.
                refused_stages[index] = Refused{issue(report::FailureStage::stage_compile, report::Reason::unsupported_interface),
                    refusal->message.substr(0U, 256U)};
                if (diagnostics.empty() && refusal_log_.size() < 8192U)
                    refusal_log_.push_back({input.effect, std::string(refusal->code), refusal->message});
                if (diagnostics.size() < 1024U) diagnostics.push_back(refused_stages[index]->diagnostic);
                continue;
            }
            auto result = stage(input, effect.programs[index], cancellation);
            if (result.artifact) {
                const auto bytes = stage_bytes(*result.artifact);
                if (bytes > limits_.stages - retained_stages) {
                    refused_stages[index] = Refused{issue(report::FailureStage::backend_translate, report::Reason::budget_exceeded), {}};
                } else { retained_stages += bytes; stages[index] = std::move(result.artifact); }
            }
            // The effect that stops the translator's process is left at once: its other stages would only stop it again.
            else if (!result.diagnostics.empty() && result.diagnostics.front().reason == runtime::DiagnosticReason::translator_stopped)
                return {{}, {}, {stage_issue(result)}};
            else refused_stages[index] = Refused{stage_issue(result), result.diagnostics.empty() ? std::string{} : result.diagnostics.front().detail.substr(0U, 256U)};
            if (refused_stages[index] && diagnostics.size() < 1024U) diagnostics.push_back(refused_stages[index]->diagnostic);
        }
        if (!stages[v] || !stages[f]) { refused[t] = stages[v] ? refused_stages[f] : refused_stages[v]; continue; }
        // What the renderer refuses for every surface is refused here, like any other effect the translator cannot draw (SAC-15).
        auto result = routing::drawable(assemble(effect, *stages[v], *stages[f], pass, {},
            shader_bone_palette::packed_uv(format, bones, v)));
        if (!result) {
            wrapper_refusal_ = result.error();
            if (refusal_log_.size() < 8192U) {
                std::string text = result.error().message;
                if (capture_glsl_ && captured_glsl_ < 40U) {
                    ++captured_glsl_;
                    const auto reflected = [](const runtime::StageArtifact& artifact) {
                        std::string rows;
                        for (const auto& item : artifact.reflection.interfaces) {
                            rows += std::string(item.direction == runtime::InterfaceDirection::input ? "in " : "out ") + item.emitted_name
                                + " src=" + item.source_name + " loc=" + (item.location ? std::to_string(*item.location) : "-")
                                + " comp=" + (item.component ? std::to_string(*item.component) : "-")
                                + " mask=" + (item.declared_component_mask ? std::to_string(*item.declared_component_mask) : "-")
                                + (item.builtin ? " builtin" : "");
                            if (item.source.availability == runtime::AssociationAvailability::public_backend_metadata) {
                                if (item.source.semantic) rows += " semantic=" + item.source.semantic->name + "/" + std::to_string(item.source.semantic->usage)
                                    + "/" + std::to_string(item.source.semantic->index);
                                if (item.source.source_register) rows += " register=" + std::to_string(item.source.source_register->register_class) + "/" + std::to_string(item.source.source_register->index);
                            } else rows += " association=unavailable";
                            rows += "\n";
                        }
                        return rows;
                    };
                    text += "\n--- vertex reflection ---\n" + reflected(*stages[v]) + "--- fragment reflection ---\n" + reflected(*stages[f]);
                    text += "\n--- vertex glsl ---\n" + stages[v]->glsl.substr(0U, 8192U) + "\n--- fragment glsl ---\n" + stages[f]->glsl.substr(0U, 8192U);
                }
                refusal_log_.push_back({input.effect, std::string(result.error().code), std::move(text)});
            }
            const auto& code = result.error().code;
            const auto reason = code == diagnostic_codes::semantic ? report::Reason::unsupported_semantic
                : code == diagnostic_codes::state ? report::Reason::unsupported_state
                : code == diagnostic_codes::resource ? report::Reason::unsupported_resource
                : code == diagnostic_codes::limit ? report::Reason::budget_exceeded : report::Reason::unsupported_interface;
            refused[t] = Refused{issue(report::FailureStage::technique_admission, reason), result.error().message.substr(0U, 256U)};
            if (diagnostics.size() < 1024U) diagnostics.push_back(refused[t]->diagnostic);
            continue;
        }
        programs[t] = std::move(result).value();
        shader_bone_palette::mark(*programs[t], bones, v);
        // Activation retains the selected technique/pass in its Variant.
        // The assembled modern material must keep legacy selectors empty.
        if (programs[t]->retained_bytes > limits_.programs - retained_programs) {
            programs[t].reset();
            refused[t] = Refused{issue(report::FailureStage::technique_admission, report::Reason::budget_exceeded), {}};
            diagnostics.push_back(refused[t]->diagnostic); break;
        }
        retained_programs += programs[t]->retained_bytes;
        validation[t].regular = shader_techniques::Validation::compatible;
    }
    auto prepared = std::make_shared<Prepared>();
    std::vector<activation::Variant> variants;
    std::size_t prepared_bytes{};
    for (std::size_t attempt = 0U; attempt < programs.size(); ++attempt) {
        const auto selected = shader_techniques::select_technique(effect, settings_, validation);
        if (!selected || !selected.value().technique) break;
        const auto t = *selected.value().technique;
        if (!programs[t]) break;
        const auto bytes = programs[t]->retained_bytes;
        if (bytes > limits_.prepared - prepared_bytes) {
            diagnostics.push_back(issue(report::FailureStage::technique_admission, report::Reason::budget_exceeded)); break;
        }
        prepared_bytes += bytes;
        const activation::Variant variant{t, 0U};
        variants.push_back(variant); prepared->programs.emplace_back(variant, std::move(*programs[t]));
        validation[t].regular = validation[t].software = shader_techniques::Validation::device;
    }
    // The techniques these settings allow: with no technique valid, selection turns away each of them at that last question.
    std::vector<activation::Technique> techniques;
    const std::vector<shader_techniques::CandidateValidation> none(effect.techniques.size());
    if (const auto allowed = shader_techniques::select_technique(effect, settings_, none))
        for (const auto& item : allowed.value().rejected) if (item.reason == shader_techniques::Rejection::validation) {
            activation::Technique technique{item.technique, std::string(effect.techniques[item.technique].name)};
            if (auto& why = refused[item.technique]) { technique.refusal = std::move(why->diagnostic); technique.detail = std::move(why->detail); }
            techniques.push_back(std::move(technique));
        }
    if (variants.empty()) {
        diagnostics.push_back(issue(report::FailureStage::technique_admission, report::Reason::admission_failure));
        return {{}, {}, std::move(diagnostics), std::move(techniques)};
    }
    return {prepared, std::move(variants), {}, std::move(techniques)};
}
activation::Admitted Compiler::admit(const activation::Input&, const activation::Prepared& prepared,
    activation::Variant variant, const activation::Cancellation& cancellation) {
    if (cancellation.cancelled()) return {{}, {issue(report::FailureStage::godot_admission, report::Reason::cancelled)}};
    const auto programs = std::dynamic_pointer_cast<const Prepared>(prepared.artifact);
    if (!programs || !prewarm_) return {};
    const auto program = std::find_if(programs->programs.begin(), programs->programs.end(),
        [&](const auto& item) { return item.first == variant; });
    if (program == programs->programs.end()) return {};
    const auto resident_limit = limits_.resident;
    const auto bytes = program->second.retained_bytes;
    auto charge = std::make_shared<Charge>(); charge->budget = budget_;
    auto used = budget_->bytes.load();
    do {
        if (used > resident_limit || bytes > resident_limit - used)
            return {{}, {issue(report::FailureStage::godot_admission, report::Reason::budget_exceeded)}, true};
    } while (!budget_->bytes.compare_exchange_weak(used, used + bytes));
    charge->bytes = bytes;
    ++work_.admissions;
    auto device = prewarm_(program->second);
    if (!device || cancellation.cancelled()) return {};
    if (!confirm_) ++work_.prewarms;
    auto resident = std::make_shared<Resident>();
    if (program->second.blend_state) {
        // Both materials of a parameter-set blend switch must be admitted before either can be selected at draw.
        Program blended = program->second;
        blended.material.pass = blended.blend_on_pass; blended.material.shared_program = blended.blend_on_program;
        blended.blend_state.reset(); blended.blend_on_program.reset();
        resident->device_blend_on = prewarm_(blended);
        if (!resident->device_blend_on || cancellation.cancelled()) return {};
        if (!confirm_) ++work_.prewarms;
    }
    resident->program = program->second; resident->technique = variant.technique; resident->device = std::move(device); resident->charge = std::move(charge);
    return {std::move(resident), {}};
}
std::vector<activation::Diagnostic> Compiler::confirm(const activation::Artifact& artifact, const activation::Cancellation& cancellation) {
    if (cancellation.cancelled()) return {issue(report::FailureStage::godot_admission, report::Reason::cancelled)};
    const auto draws = [&](const std::shared_ptr<const activation::Artifact>& device) {
        if (!device || !confirm_(*device)) return false;
        ++work_.prewarms;
        return true;
    };
    const auto* resident = dynamic_cast<const Resident*>(&artifact);
    // Both materials of a blend switch, as in admit.
    if (!resident || !draws(resident->device) || (resident->device_blend_on && !draws(resident->device_blend_on)))
        return {issue(report::FailureStage::godot_admission, report::Reason::admission_failure)};
    return {};
}
activation::Operations Compiler::operations() {
    activation::Operations result{[this](const auto& input, const auto& cancellation) { return prepare(input, cancellation); },
        [this](const auto& input, const auto& prepared, auto variant, const auto& cancellation) {
            return admit(input, prepared, variant, cancellation);
        }};
    if (confirm_) {
        result.confirm = [this](const auto&, const auto& artifact, const auto& cancellation) { return confirm(artifact, cancellation); };
        result.together = together_;
    }
    return result;
}
std::size_t Compiler::resident_bytes() const noexcept { return budget_->bytes.load(); }
const Resident* find(const activation::Generation& generation, std::string_view effect, std::size_t rank) noexcept {
    const auto found = std::lower_bound(generation.effects.begin(), generation.effects.end(), effect,
        [](const auto& item, std::string_view name) { return item.input.effect < name; });
    if (found == generation.effects.end() || found->input.effect != effect) return nullptr;
    for (const auto& variant : found->variants) if (variant.route == report::Route::translated)
        if (const auto* resident = dynamic_cast<const Resident*>(variant.artifact.get())) {
            if (rank == 0U) return resident;
            --rank;
        }
    return nullptr;
}
bool admits_any(const activation::Generation& generation) noexcept {
    return std::any_of(generation.effects.begin(), generation.effects.end(),
        [&](const auto& effect) { return find(generation, effect.input.effect) != nullptr; });
}
} // namespace eawr::presentation::shader_material
