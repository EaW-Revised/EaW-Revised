#pragma once
#include <cstdint>

namespace eawr::presentation::godot_backend {
// Private, same-build Windows x64 parent/child protocol; synchronization uses
// inherited auto-reset events. One request is outstanding at a time.
// Mapping layout: this header, the source bytes, one RGBA frame (output_size), then
// one audio slot (audio_slot bytes, chosen by the parent; 0 without an audio track) at
// bink_audio_offset.
struct BinkExchange {
    std::uint32_t version{2};
    std::uint32_t command{}; // 0 open, 1 next, 2 exit
    std::uint32_t status{};  // 0 pending, 1 success, 2 failure
    std::uint32_t source_size{};
    std::uint32_t output_size{};
    std::uint32_t width{}, height{}, frames{}, rate_numerator{}, rate_denominator{};
    std::uint32_t selected_frame{}, trace_first[3]{}, trace_last{};
    // #9022 movie audio (track 0, 16-bit PCM). The parent sets audio_slot; the child reports the
    // opened track's format (0 channels = no audio: no track, or it failed its checks) and, per
    // frame, audio_size bytes of interleaved samples in the slot.
    std::uint32_t audio_slot{};
    std::uint32_t audio_rate{}, audio_channels{}, audio_bits{}, audio_max{};
    std::uint32_t audio_size{};
};
inline constexpr std::uint32_t bink_exchange_version = 2;
// The audio slot's offset from the mapping's start, 64-byte aligned: the DLL's audio decoder
// faults on a destination that is not 16-byte aligned (#9022 probe on a build-pool host, 12-01).
[[nodiscard]] inline constexpr std::uint64_t bink_audio_offset(const std::uint64_t source_size,
                                                               const std::uint64_t output_size) {
    return (sizeof(BinkExchange) + source_size + output_size + 63U) & ~std::uint64_t{63};
}
inline constexpr std::uint64_t bink_memory_budget = 256ULL * 1024ULL * 1024ULL;
} // namespace eawr::presentation::godot_backend
