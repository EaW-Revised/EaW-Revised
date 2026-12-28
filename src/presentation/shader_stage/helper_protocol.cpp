#include "helper_protocol.hpp"
#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace eawr::presentation::shader_runtime::helper {
namespace {
constexpr std::string_view request_mark = "EAWRHQ01", answer_mark = "EAWRHA01";
constexpr std::size_t request_head = 16U;
constexpr std::uint32_t kind_result = 1U, kind_refusal = 2U;
void put(std::vector<std::byte>& out, const std::uint32_t value) {
    for (unsigned shift = 0U; shift < 32U; shift += 8U) out.push_back(static_cast<std::byte>(value >> shift));
}
std::uint32_t get(const std::span<const std::byte> in, const std::size_t at) {
    std::uint32_t value{};
    for (unsigned index = 0U; index < 4U; ++index) value |= std::to_integer<std::uint32_t>(in[at + index]) << (index * 8U);
    return value;
}
void put(std::vector<std::byte>& out, const std::span<const std::byte> bytes) { out.insert(out.end(), bytes.begin(), bytes.end()); }
bool starts(const std::span<const std::byte> in, const std::string_view mark) {
    return in.size() >= mark.size() && std::equal(mark.begin(), mark.end(), in.begin(),
        [](const char a, const std::byte b) { return static_cast<unsigned char>(a) == std::to_integer<unsigned char>(b); });
}
constexpr std::array phases{DiagnosticPhase::stage_input, DiagnosticPhase::descriptor_scan, DiagnosticPhase::stage_compile,
    DiagnosticPhase::backend_translate, DiagnosticPhase::reflection};
constexpr std::array reasons{DiagnosticReason::malformed_stage, DiagnosticReason::unsupported_profile,
    DiagnosticReason::unsupported_option, DiagnosticReason::unsupported_resource, DiagnosticReason::unsupported_interface,
    DiagnosticReason::compiler_failure, DiagnosticReason::backend_failure, DiagnosticReason::budget_exceeded,
    DiagnosticReason::reflection_failure, DiagnosticReason::invalid_shader};
std::vector<std::byte> refusal(const DiagnosticPhase phase, const DiagnosticReason reason) {
    std::vector<std::byte> out;
    put(out, std::as_bytes(std::span(answer_mark)));
    put(out, kind_refusal);
    put(out, static_cast<std::uint32_t>(phase));
    put(out, static_cast<std::uint32_t>(reason));
    return out;
}
} // namespace

std::vector<std::byte> encode_request(const assets::EffectProgram& program, const PreparedStageRequest& asked) {
    std::vector<std::byte> out;
    out.reserve(request_head + asked.canonical_options_manifest.size() + program.bytes.size());
    put(out, std::as_bytes(std::span(request_mark)));
    put(out, static_cast<std::uint32_t>(asked.canonical_options_manifest.size()));
    put(out, static_cast<std::uint32_t>(program.bytes.size()));
    put(out, std::span<const std::byte>(asked.canonical_options_manifest));
    put(out, std::span<const std::byte>(program.bytes.data(), program.bytes.size()));
    return out;
}
std::optional<Request> decode_request(const std::span<const std::byte> bytes) {
    if (bytes.size() < request_head || !starts(bytes, request_mark)) return {};
    const std::size_t options = get(bytes, 8U), program = get(bytes, 12U), rest = bytes.size() - request_head;
    const StageLimits limits;
    if (options > rest || program != rest - options || program > limits.input_bytes || options > limits.metadata_bytes) return {};
    try {
        const auto text = bytes.subspan(request_head + options);
        return Request{detail::read_options(bytes.subspan(request_head, options), limits), {text.begin(), text.end()}};
    } catch (const detail::Failure&) {
        return {};
    }
}
std::vector<std::byte> encode_answer(const StageResult& result) {
    if (!result.artifact) {
        if (result.diagnostics.empty()) return refusal(DiagnosticPhase::backend_translate, DiagnosticReason::backend_failure);
        return refusal(result.diagnostics.front().phase, result.diagnostics.front().reason);
    }
    const auto envelope = encode_stage_result(*result.artifact);
    if (!envelope.bytes) return refusal(DiagnosticPhase::reflection,
        envelope.diagnostics.empty() ? DiagnosticReason::backend_failure : envelope.diagnostics.front().reason);
    std::vector<std::byte> out;
    out.reserve(answer_head + envelope.bytes->size());
    put(out, std::as_bytes(std::span(answer_mark)));
    put(out, kind_result);
    put(out, 0U);
    put(out, 0U);
    put(out, std::span<const std::byte>(*envelope.bytes));
    return out;
}
std::optional<StageResult> decode_answer(const std::span<const std::byte> bytes, const PreparedStageRequest& asked) {
    if (bytes.size() < answer_head || !starts(bytes, answer_mark)) return {};
    const auto kind = get(bytes, 8U), first = get(bytes, 12U), second = get(bytes, 16U);
    const auto rest = bytes.subspan(answer_head);
    if (kind == kind_result && first == 0U && second == 0U) {
        auto result = reuse_stage_result(rest, asked);
        if (!result.artifact) return {};
        return result;
    }
    if (kind != kind_refusal || !rest.empty()) return {};
    const auto phase = std::find_if(phases.begin(), phases.end(), [&](const auto item) { return static_cast<std::uint32_t>(item) == first; });
    const auto reason = std::find_if(reasons.begin(), reasons.end(), [&](const auto item) { return static_cast<std::uint32_t>(item) == second; });
    if (phase == phases.end() || reason == reasons.end()) return {};
    return StageResult{{}, {{*phase, *reason, Severity::error, std::nullopt, "the translator refused this stage"}}};
}
std::vector<std::byte> answer_request(CompilerSession& session, const std::span<const std::byte> request) {
    const auto asked = decode_request(request);
    if (!asked) return refusal(DiagnosticPhase::stage_input, DiagnosticReason::malformed_stage);
    const auto program = assets::read_shader_program(asked->program);
    if (!program) return refusal(DiagnosticPhase::stage_input, DiagnosticReason::malformed_stage);
    return encode_answer(translate_stage(session, program.value(), asked->options));
}
} // namespace eawr::presentation::shader_runtime::helper
