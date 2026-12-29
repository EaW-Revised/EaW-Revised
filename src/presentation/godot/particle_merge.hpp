#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// Engine-free pieces of the opt-in additive merge: several emitters' streams are joined into one
// surface by laying their vertices end to end and shifting each stream's indices by the number of
// vertices before it.

// Appends `indices` shifted by `offset`; the stream's own order is kept.
inline void append_rebased_indices(const std::span<const std::uint32_t> indices, const std::uint32_t offset,
                                   std::vector<std::uint32_t>& out) {
    for (const std::uint32_t index : indices) out.push_back(index + offset);
}

// Writes `topology` into a zeroed index buffer of `capacity` indices of `stride` (2 or 4) bytes.
// Slots past the live indices stay zero: degenerate triangles, as the per-emitter surfaces do.
inline void write_index_bytes(const std::span<const std::uint32_t> topology, const std::size_t stride,
                              const std::size_t capacity, std::uint8_t* output) {
    std::memset(output, 0, capacity * stride);
    for (std::size_t index = 0; index < topology.size() && index < capacity; ++index) {
        if (stride == sizeof(std::uint16_t)) {
            const auto value = static_cast<std::uint16_t>(topology[index]);
            std::memcpy(output + index * stride, &value, sizeof(value));
        } else {
            std::memcpy(output + index * stride, &topology[index], sizeof(std::uint32_t));
        }
    }
}

// #8471: whether two packed buffers hold the same bytes; buffers of different sizes never do. The merged
// emitters compare the bytes they packed this frame with the ones the group last took (exact, unlike a hash).
[[nodiscard]] inline bool same_bytes(const std::uint8_t* previous, const std::int64_t previous_size,
                                     const std::uint8_t* current, const std::int64_t current_size) noexcept {
    if (previous_size != current_size || previous_size < 0) return false;
    if (previous_size == 0) return true;
    return previous != nullptr && current != nullptr
        && std::memcmp(previous, current, static_cast<std::size_t>(previous_size)) == 0;
}

// Only the group's final arrays cross the renderer boundary. Each emitter stages two
// contiguous planes in ordinary CPU storage, keeping the previous commit for exact comparison.
class MergedEmitterBytes final {
public:
    void prepare(const std::size_t vertex_bytes, const std::size_t attribute_bytes) {
        if (vertex_bytes > current_.max_size() || attribute_bytes > current_.max_size() - vertex_bytes)
            throw std::length_error("merged particle buffer too large");
        const auto size = vertex_bytes + attribute_bytes;
        if (pending_) {
            // A second pack before commit replaces the pending data and always dirties the group.
            current_.resize(size);
        } else {
            previous_.resize(size);
            current_.swap(previous_);
        }
        comparable_ = !pending_ && split_ == vertex_bytes;
        pending_ = true;
        split_ = vertex_bytes;
    }

    [[nodiscard]] std::uint8_t* vertices() noexcept { return current_.data(); }
    [[nodiscard]] std::uint8_t* attributes() noexcept { return current_.data() + split_; }
    [[nodiscard]] bool unchanged() const noexcept {
        return comparable_ && same_bytes(previous_.data(), static_cast<std::int64_t>(previous_.size()),
            current_.data(), static_cast<std::int64_t>(current_.size()));
    }
    void commit() noexcept { pending_ = false; }

private:
    std::vector<std::uint8_t> current_, previous_;
    std::size_t split_{};
    bool pending_{}, comparable_{};
};

// One merged emitter's part of its group: what it packed, what the group last took, and whether a pack, a commit, a
// leave or a rejoin changes the group's mesh. A pack runs on a worker and touches only this object; the rest runs on
// the caller thread. Each bool answer says that the group is dirty.
class MergedEmitterStream final {
public:
    // The caller writes every byte of vertices() and attributes() between begin_pack and end_pack.
    void begin_pack(const std::size_t vertices, const std::size_t vertex_stride, const std::size_t attribute_stride) {
        bytes_.prepare(vertices * vertex_stride, vertices * attribute_stride);
        live_vertices_ = vertices;
    }
    void end_pack(const std::span<const std::uint32_t> indices) {
        const bool same_topology = committed_vertices_ == live_vertices_
            && std::equal(indices_.begin(), indices_.end(), indices.begin(), indices.end());
        unchanged_ = same_topology && bytes_.unchanged();
        if (!same_topology) indices_.assign(indices.begin(), indices.end());
    }
    // An empty stream was prepared: nothing to pack.
    void pack_empty() noexcept { live_vertices_ = 0; }

    // The group takes a nonempty packed stream.
    [[nodiscard]] bool commit() noexcept {
        const bool dirties = !in_group_ || !unchanged_;
        in_group_ = true;
        committed_vertices_ = live_vertices_;
        bytes_.commit();
        return dirties;
    }
    // The emitter has nothing to draw any more; the caller also leaves the group.
    void commit_empty() noexcept {
        live_vertices_ = committed_vertices_ = 0;
        bytes_.commit();
    }
    [[nodiscard]] bool leave() noexcept { return std::exchange(in_group_, false); }
    // Shown again: the stream it held when it left is drawn as it is.
    [[nodiscard]] bool can_rejoin() const noexcept { return !in_group_ && live_vertices_ != 0; }
    [[nodiscard]] bool rejoin() noexcept { return can_rejoin() && !std::exchange(in_group_, true); }

    [[nodiscard]] bool in_group() const noexcept { return in_group_; }
    [[nodiscard]] std::size_t live_vertices() const noexcept { return live_vertices_; }
    [[nodiscard]] const std::vector<std::uint32_t>& indices() const noexcept { return indices_; }
    [[nodiscard]] std::uint8_t* vertices() noexcept { return bytes_.vertices(); }
    [[nodiscard]] std::uint8_t* attributes() noexcept { return bytes_.attributes(); }

private:
    MergedEmitterBytes bytes_;
    std::vector<std::uint32_t> indices_;
    std::size_t live_vertices_{}, committed_vertices_{};
    bool unchanged_{}, in_group_{};
};

// `--eawr-particle-merge-additive [on|off]`: the merge is on by default; the flag turns it off only
// with the value "off". A bare flag, "on" or any other next argument leaves it on (the next
// argument is another option then, not a value).
[[nodiscard]] inline bool merge_additive_from_argument(const std::string_view next_argument) {
    return next_argument != "off";
}

} // namespace eawr::presentation::godot_backend::detail
