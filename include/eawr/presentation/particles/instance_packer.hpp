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
//   4. bounds (serial, O(emitters)):    per-emitter boxes merged into each batch's box.
// The output is the same bytes with or without an executor and for any number of its threads: offsets come from
// emitter order. Rows are not sorted: the batches are for order-independent (additive) blending.

#include "eawr/presentation/particles/render.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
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

struct Batch final {
    const Row* data{};  // this frame's `count` rows: the packer's own storage, or the RowTarget's
    std::size_t count{};
    Bounds bounds;
    std::vector<Row> own;  // the storage when there is no RowTarget; grows, never shrinks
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
//   std::uint32_t batch_of(std::size_t emitter) const;   // < the batch count passed to pack()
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

// Geometric growth, so a steady frame reallocates nothing.
inline void reserve_rows(std::vector<Row>& rows, const std::size_t need) {
    if (rows.size() >= need) return;
    rows.resize(std::max(need, rows.size() + rows.size() / 2));
}
}  // namespace detail

class Packer final {
public:
    // Packs one frame of `batch_count` batches. `executor` may be null.
    template <class Source>
    void pack(const Source& source, std::size_t batch_count, const StepExecutor* executor = nullptr,
        RowTarget* target = nullptr);

    // The batches of the last pack(); entries past its batch count are stale.
    [[nodiscard]] const std::vector<Batch>& batches() const noexcept { return batches_; }
    [[nodiscard]] std::size_t total_rows() const noexcept {
        std::size_t total = 0;
        for (const auto& batch : batches_) total += batch.count;
        return total;
    }

private:
    std::vector<Batch> batches_;
    std::vector<std::size_t> counts_, offsets_;
    std::vector<Bounds> emitter_bounds_;
    std::vector<Row*> write_;  // per batch: where the writers put its rows
};

template <class Source>
void Packer::pack(const Source& source, const std::size_t batch_count, const StepExecutor* executor, RowTarget* target) {
    const std::size_t emitters = source.emitter_count();
    if (batches_.size() < batch_count) batches_.resize(batch_count);
    for (auto& batch : batches_) {
        batch.count = 0;
        batch.bounds = Bounds{};
        batch.data = nullptr;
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
    for (std::size_t emitter = 0; emitter < emitters; ++emitter) {
        Batch& batch = batches_[source.batch_of(emitter)];
        offsets_[emitter] = batch.count;
        batch.count += counts_[emitter];
    }
    write_.assign(batch_count, nullptr);
    for (std::size_t index = 0; index < batch_count; ++index) {
        Batch& batch = batches_[index];
        if (target != nullptr) {
            write_[index] = batch.count != 0 ? target->rows(index, batch.count) : nullptr;
        } else {
            detail::reserve_rows(batch.own, batch.count);
            write_[index] = batch.own.data();
        }
        batch.data = write_[index];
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
}

}  // namespace eawr::presentation::particles::packing
