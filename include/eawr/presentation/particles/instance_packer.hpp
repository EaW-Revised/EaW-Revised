#pragma once

// Packs the instanced particle rows of a frame (VertexStream::rows, render.hpp) into one buffer per batch, so a backend
// can draw every particle of a batch with one instanced draw (the Godot backend: one MultiMesh per group of emitters that
// share program, texture and priority). No engine or game code: the caller describes its emitters through a Source
// (below) and the backend uploads each batch's rows once a frame.
//
// One frame:
//   1. count  (parallel over emitters): how many rows each emitter writes;
//   2. place  (serial, O(emitters)):    each emitter's first row in its batch, by a running sum in emitter order;
//   3. write  (parallel over emitters): every emitter writes its rows straight into its batch's buffer;
//   4. bounds (serial, O(emitters)):    per-emitter boxes merged into each batch's box;
//   5. sort   (parallel over batches):  sorting batches are ordered farthest first.
// The output is the same bytes with or without an executor and for any number of its threads: offsets come from
// emitter order, and the sort is stable, so equal distances keep row order.

#include "eawr/presentation/particles/render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace eawr::presentation::particles::packing {

// One particle, 80 bytes: Godot's MultiMesh row with TRANSFORM_3D (12 floats, used as raw data), colour (4) and custom
// data (4). The Godot backend's instanced vertex stage reads it as
//   r0     centre x, y, z (render basis), size (the quad's half-extent)
//   r1     UV cell: u0, v0, du, dv
//   r2     unused (zero)
//   color  r, g, b, a
//   custom rotation (radians), 1 when the quad lies in the world XY plane instead of facing the camera, 0, 0
struct Row final {
    float r0[4];
    float r1[4];
    float r2[4];
    float color[4];
    float custom[4];
};
static_assert(sizeof(Row) == 80, "Row must stay Godot's 20-float MultiMesh layout");

struct Bounds final {
    float min[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float max[3]{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

    [[nodiscard]] bool valid() const noexcept { return min[0] <= max[0]; }
    // A sphere of `radius` around `point`: it holds the quad at any rotation when radius = |size| * sqrt(2).
    void add(const float point[3], const float radius) noexcept {
        for (int axis = 0; axis < 3; ++axis) {
            min[axis] = std::min(min[axis], point[axis] - radius);
            max[axis] = std::max(max[axis], point[axis] + radius);
        }
    }
    void merge(const Bounds& other) noexcept {
        for (int axis = 0; axis < 3; ++axis) {
            min[axis] = std::min(min[axis], other.min[axis]);
            max[axis] = std::max(max[axis], other.max[axis]);
        }
    }
};

// Adds one row's quad to a box with the radius rule above. Row writers call it as they write.
inline void include_row(Bounds& bounds, const Row& row) noexcept {
    bounds.add(row.r0, std::fabs(row.r0[3]) * 1.41421356F);
}

struct BatchSpec final {
    // Every row farthest first.
    bool sort_back_to_front{};
    // Emitters farthest first by the distance from the camera to the centre of their bounds, each emitter's rows kept
    // together and in the order its writer gave them. This is the order the renderer gives per-emitter transparent draws
    // (Godot 4 sorts transparent instances by the distance from the camera origin to the centre of their AABB), so an
    // alpha-blended batch keeps the per-emitter look. Ignored when sort_back_to_front is set.
    bool sort_emitters_back_to_front{};
};

struct Batch final {
    const Row* data{};  // this frame's `count` rows: the packer's own storage, or the RowTarget's
    std::size_t count{};
    Bounds bounds;
    std::vector<Row> own;      // the storage when there is no RowTarget; grows, never shrinks
    std::vector<Row> staging;  // sorting batches are written here, then gathered in order into `data`
};

// Optional: where each batch's final rows go, so they are written straight into a backend buffer (a Godot
// PackedFloat32Array) with no copy afterwards. rows() is called on the packing thread, once per batch with rows per frame,
// before any row is written; it returns room for at least `count` rows that stays valid until the next pack().
class RowTarget {
public:
    virtual ~RowTarget() = default;
    virtual Row* rows(std::size_t batch, std::size_t count) = 0;

protected:
    RowTarget() = default;
    RowTarget(const RowTarget&) = default;
    RowTarget& operator=(const RowTarget&) = default;
};

// What the caller provides. count() and write() may run on any executor thread at once for different emitters, so each
// reads only its own emitter's state.
//
//   std::size_t   emitter_count() const;
//   std::uint32_t batch_of(std::size_t emitter) const;   // < the number of BatchSpecs passed to pack()
//   std::size_t   count(std::size_t emitter) const;      // EXACTLY the rows write(emitter) produces
//   void          write(std::size_t emitter, Row* out, Bounds& bounds) const;

namespace detail {
// Runs body(begin, end) over [0, count) in slices of at least `grain` items on the executor, or on the calling thread when
// there is none or it has one participant. A run the executor could not complete is repeated on the calling thread:
// every pass writes only its own slots, so repeating it gives the same result.
template <class Body>
void parallel_for(const StepExecutor* executor, const std::size_t count, const std::size_t grain, const Body& body) {
    if (count == 0) return;
    const std::size_t participants = executor != nullptr ? executor->participants() : 1;
    const std::size_t slices = std::min((count + grain - 1) / grain, participants * 4);
    if (executor == nullptr || participants <= 1 || slices <= 1) {
        body(std::size_t{0}, count);
        return;
    }
    const std::size_t per_slice = (count + slices - 1) / slices;
    const bool ran = executor->run(slices, [&](const std::size_t slice) {
        const std::size_t begin = slice * per_slice;
        const std::size_t end = std::min(count, begin + per_slice);
        if (begin < end) body(begin, end);
    });
    if (!ran) body(std::size_t{0}, count);
}

// Stable LSD radix sort on Key::order, three 11-bit passes. Being stable, equal keys keep their row order (the same
// tie-break as sorting by (order, index)). The result is in `keys`; `scratch` is working storage.
template <class Key>
void radix_sort(std::vector<Key>& keys, std::vector<Key>& scratch) {
    const std::size_t count = keys.size();
    if (count == 0) return;
    scratch.resize(count);
    Key* source = keys.data();
    Key* destination = scratch.data();
    for (unsigned pass = 0; pass < 3; ++pass) {
        const unsigned shift = pass * 11U;
        std::array<std::size_t, 2048> histogram{};  // on the stack: a steady frame allocates nothing
        for (std::size_t index = 0; index < count; ++index) ++histogram[(source[index].order >> shift) & 2047U];
        if (histogram[(source[0].order >> shift) & 2047U] == count) continue;  // every key shares this digit
        std::size_t sum = 0;
        for (auto& bucket : histogram) {
            const std::size_t size = bucket;
            bucket = sum;
            sum += size;
        }
        for (std::size_t index = 0; index < count; ++index)
            destination[histogram[(source[index].order >> shift) & 2047U]++] = source[index];
        std::swap(source, destination);
    }
    if (source != keys.data()) keys.swap(scratch);
}

// Geometric growth, so a steady frame reallocates nothing.
inline void reserve_rows(std::vector<Row>& rows, const std::size_t need) {
    if (rows.size() >= need) return;
    rows.resize(std::max(need, rows.size() + rows.size() / 2));
}
}  // namespace detail

class Packer final {
public:
    // Packs one frame. `camera` is the eye in the rows' basis (used only by sorting batches). `executor` may be null.
    template <class Source>
    void pack(const Source& source, const std::vector<BatchSpec>& specs, const float camera[3],
        const StepExecutor* executor = nullptr, RowTarget* target = nullptr);

    [[nodiscard]] const std::vector<Batch>& batches() const noexcept { return batches_; }
    [[nodiscard]] std::size_t total_rows() const noexcept {
        std::size_t total = 0;
        for (const auto& batch : batches_) total += batch.count;
        return total;
    }

private:
    struct Key final {
        std::uint32_t order;  // the inverted bits of the squared distance: ascending order = farthest first
        std::uint32_t index;
    };
    std::vector<Batch> batches_;
    std::vector<std::size_t> counts_, offsets_;
    std::vector<Bounds> emitter_bounds_;
    std::vector<std::vector<Key>> keys_, key_scratch_;
    std::vector<Row*> final_, write_;                         // per batch: where the rows end up, where writers put them
    std::vector<std::vector<std::uint32_t>> batch_emitters_;  // per batch: its emitters with rows, in emitter order
    std::vector<std::uint32_t> sort_list_;
};

template <class Source>
void Packer::pack(const Source& source, const std::vector<BatchSpec>& specs, const float camera[3],
    const StepExecutor* executor, RowTarget* target) {
    const std::size_t emitters = source.emitter_count();
    const std::size_t batch_count = specs.size();
    if (batches_.size() < batch_count) batches_.resize(batch_count);
    for (std::size_t batch = 0; batch < batch_count; ++batch) {
        batches_[batch].count = 0;
        batches_[batch].bounds = Bounds{};
        batches_[batch].data = nullptr;
    }
    counts_.resize(emitters);
    offsets_.resize(emitters);
    emitter_bounds_.resize(emitters);
    constexpr std::size_t grain = 32;

    // 1. count
    detail::parallel_for(executor, emitters, grain, [&](const std::size_t begin, const std::size_t end) {
        for (std::size_t emitter = begin; emitter < end; ++emitter) counts_[emitter] = source.count(emitter);
    });

    // 2. place: emitter order fixes every offset, so the layout never depends on the thread count
    if (batch_emitters_.size() < batch_count) batch_emitters_.resize(batch_count);
    for (std::size_t batch = 0; batch < batch_count; ++batch) batch_emitters_[batch].clear();
    for (std::size_t emitter = 0; emitter < emitters; ++emitter) {
        const std::uint32_t batch_index = source.batch_of(emitter);
        Batch& batch = batches_[batch_index];
        offsets_[emitter] = batch.count;
        batch.count += counts_[emitter];
        if (counts_[emitter] != 0) batch_emitters_[batch_index].push_back(static_cast<std::uint32_t>(emitter));
    }
    final_.assign(batch_count, nullptr);
    write_.assign(batch_count, nullptr);
    for (std::size_t index = 0; index < batch_count; ++index) {
        Batch& batch = batches_[index];
        if (target != nullptr) {
            final_[index] = batch.count != 0 ? target->rows(index, batch.count) : nullptr;
        } else {
            detail::reserve_rows(batch.own, batch.count);
            final_[index] = batch.own.data();
        }
        if ((specs[index].sort_back_to_front || specs[index].sort_emitters_back_to_front) && batch.count > 1) {
            detail::reserve_rows(batch.staging, batch.count);
            write_[index] = batch.staging.data();
        } else {
            write_[index] = final_[index];
        }
        batch.data = final_[index];
    }

    // 3. write, straight into the batch buffers
    detail::parallel_for(executor, emitters, grain, [&](const std::size_t begin, const std::size_t end) {
        for (std::size_t emitter = begin; emitter < end; ++emitter) {
            emitter_bounds_[emitter] = Bounds{};
            if (counts_[emitter] == 0) continue;
            source.write(emitter, write_[source.batch_of(emitter)] + offsets_[emitter], emitter_bounds_[emitter]);
        }
    });

    // 4. bounds
    for (std::size_t emitter = 0; emitter < emitters; ++emitter)
        if (counts_[emitter] != 0) batches_[source.batch_of(emitter)].bounds.merge(emitter_bounds_[emitter]);

    // 5. sort; ties keep row order, so the result is the same for any thread count
    sort_list_.clear();
    for (std::size_t batch = 0; batch < batch_count; ++batch)
        if ((specs[batch].sort_back_to_front || specs[batch].sort_emitters_back_to_front) && batches_[batch].count > 1)
            sort_list_.push_back(static_cast<std::uint32_t>(batch));
    if (keys_.size() < batch_count) keys_.resize(batch_count);
    if (key_scratch_.size() < batch_count) key_scratch_.resize(batch_count);
    const float eye_x = camera[0], eye_y = camera[1], eye_z = camera[2];
    detail::parallel_for(executor, sort_list_.size(), 1, [&](const std::size_t begin, const std::size_t end) {
        for (std::size_t slot = begin; slot < end; ++slot) {
            const std::uint32_t index = sort_list_[slot];
            Batch& batch = batches_[index];
            const Row* staged = write_[index];
            auto& keys = keys_[index];
            keys.resize(batch.count);
            // a non-negative float's bits order like the float; inverted, ascending is farthest first
            const auto order_of = [&](const float x, const float y, const float z) {
                const float dx = x - eye_x, dy = y - eye_y, dz = z - eye_z;
                const float squared = dx * dx + dy * dy + dz * dz;
                std::uint32_t bits{};
                std::memcpy(&bits, &squared, sizeof bits);
                return ~bits;
            };
            if (specs[index].sort_back_to_front) {
                for (std::size_t row = 0; row < batch.count; ++row) {
                    const float* centre = staged[row].r0;
                    keys[row] = Key{order_of(centre[0], centre[1], centre[2]), static_cast<std::uint32_t>(row)};
                }
            } else {
                // one key per emitter, from its bounds centre; the stable sort keeps each emitter's rows in order
                for (const std::uint32_t emitter : batch_emitters_[index]) {
                    const Bounds& box = emitter_bounds_[emitter];
                    const std::uint32_t order = order_of(0.5F * (box.min[0] + box.max[0]),
                        0.5F * (box.min[1] + box.max[1]), 0.5F * (box.min[2] + box.max[2]));
                    for (std::size_t row = offsets_[emitter]; row < offsets_[emitter] + counts_[emitter]; ++row)
                        keys[row] = Key{order, static_cast<std::uint32_t>(row)};
                }
            }
            detail::radix_sort(keys, key_scratch_[index]);
            Row* out = final_[index];
            for (std::size_t row = 0; row < batch.count; ++row) out[row] = staged[keys[row].index];
        }
    });
}

}  // namespace eawr::presentation::particles::packing
