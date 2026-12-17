#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>

namespace eawr::core::host::detail {

// Fixed-capacity version of the variable length Windows reply. Incomplete replies
// leave the volume unclassified, including a volume with more than 32 extents.
template<class Extent>
struct VolumeExtents {
    std::uint32_t count{};
    Extent extents[32]{};
};

template<class Extent, class Probe>
[[nodiscard]] std::optional<bool> backing_seek_penalty(
    const VolumeExtents<Extent>& reply, const std::size_t bytes, Probe probe) {
    if (reply.count == 0 || reply.count > std::size(reply.extents)
        || bytes < offsetof(VolumeExtents<Extent>, extents) + reply.count * sizeof(Extent)) return std::nullopt;
    bool unknown = false;
    for (std::size_t i = 0; i < reply.count; ++i) {
        const auto disk = reply.extents[i].DiskNumber;
        if (disk == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
        std::size_t first = 0;
        while (first < i && reply.extents[first].DiskNumber != disk) ++first;
        if (first < i) continue;
        const auto penalty = probe(disk);
        if (penalty.value_or(false)) return true;
        if (!penalty) unknown = true;
    }
    if (unknown) return std::nullopt;
    return false;
}

} // namespace eawr::core::host::detail
