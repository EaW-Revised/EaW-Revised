#pragma once
// What the game and the translator's own process say to each other (docs/behaviour/shader-helper.md). Shared by the client, the
// helper program and their tests.
#include "eawr/presentation/shader_stage.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace eawr::presentation::shader_runtime::helper {
inline constexpr std::uint32_t exchange_magic = 0x48535245U, exchange_version = 1U;
// The largest answer is a stage envelope at its own limit and the answer's head.
inline constexpr std::size_t answer_head = 20U, capacity = StageLimits{}.envelope_bytes + answer_head;
// `taken`: the helper has begun to read the request, so what happens from here on is this request's doing.
enum class Status : std::uint32_t { waiting = 0U, ready = 1U, package_refused = 2U, answered = 3U, taken = 4U };
// The head of the shared memory; `capacity` bytes follow it. The game writes a request there, the helper overwrites it with
// the answer. Neither side reads a field twice. Both fill in the versions, and each refuses the other when one differs: the
// refusals of an older helper would otherwise be stored as those of this game's checks.
struct Exchange {
    std::uint32_t magic{exchange_magic}, version{exchange_version};
    std::uint32_t checks{stage_check_version}, status{};
    std::uint64_t capacity{}, request_size{}, answer_size{};
};
static_assert(sizeof(Exchange) == 40U);
[[nodiscard]] constexpr bool same_versions(const Exchange& other) noexcept {
    return other.magic == exchange_magic && other.version == exchange_version && other.checks == stage_check_version
        && other.capacity == capacity;
}

struct Request {
    StageOptions options; // as asked for
    std::vector<std::byte> program;
};
[[nodiscard]] std::vector<std::byte> encode_request(const assets::EffectProgram& program, const PreparedStageRequest& asked);
// Empty: not a request.
[[nodiscard]] std::optional<Request> decode_request(std::span<const std::byte> bytes);
[[nodiscard]] std::vector<std::byte> encode_answer(const StageResult& result);
// Empty: not an answer to this request. A result is checked like a stored one; a refusal is one of our finite phases and
// reasons that a translation can end with.
[[nodiscard]] std::optional<StageResult> decode_answer(std::span<const std::byte> bytes, const PreparedStageRequest& asked);
// The helper's work on one request.
[[nodiscard]] std::vector<std::byte> answer_request(CompilerSession& session, std::span<const std::byte> request);
} // namespace eawr::presentation::shader_runtime::helper
