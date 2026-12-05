// Instanced particles: the rows build_rows writes, the stream bookkeeping around them, and the packer that gathers them
// into one buffer per batch (instance_packer.hpp). Synthetic particles only.

#include "render_test_support.hpp"

#include "eawr/presentation/particles/instance_packer.hpp"

#include <cstring>

namespace particle_render_contracts {
namespace {

namespace packing = particles::packing;

// The four corners append_quad builds for an ordinary quad, from a row's inputs: the corner order (-s,+s), (-s,-s),
// (+s,+s), (+s,-s) rotated by the row's angle in the plane of the two axes, and the matching UV corners. This is the
// expansion the instanced vertex stage performs.
struct Corner final { particles::Vec3 position; float u, v; };
particles::Vec3 along(const particles::Vec3 origin, const particles::Vec3 axis_x, const float x,
    const particles::Vec3 axis_y, const float y) {
    return {origin.x + axis_x.x * x + axis_y.x * y, origin.y + axis_x.y * x + axis_y.y * y,
        origin.z + axis_x.z * x + axis_y.z * y};
}
std::array<Corner, 4> expand(const particles::InstanceRow& row, const particles::Vec3 axis_x, const particles::Vec3 axis_y) {
    const float size = row.size, c = std::cos(row.rotation), s = std::sin(row.rotation);
    const std::array<std::array<float, 2>, 4> local{{{-size, size}, {-size, -size}, {size, size}, {size, -size}}};
    const particles::Vec4 uv = row.texcoords;
    const std::array<std::array<float, 2>, 4> texcoords{{
        {uv.x, uv.y}, {uv.x, uv.y + uv.w}, {uv.x + uv.z, uv.y}, {uv.x + uv.z, uv.y + uv.w}}};
    std::array<Corner, 4> corners{};
    for (std::size_t corner = 0; corner < 4; ++corner) {
        const float x = local[corner][0] * c - local[corner][1] * s;
        const float y = local[corner][0] * s + local[corner][1] * c;
        corners[corner] = {along(row.position, axis_x, x, axis_y, y), texcoords[corner][0], texcoords[corner][1]};
    }
    return corners;
}

std::vector<particles::Particle> varied_particles() {
    std::vector<particles::Particle> live(40);
    for (std::size_t index = 0; index < live.size(); ++index) {
        auto& particle = live[index];
        particle.id = index + 1;
        particle.emitter_index = index % 2;
        particle.draw_slot = (index * 5) % 13;
        particle.draw_eligible = index % 7 != 3;
        particle.position = {static_cast<float>(index % 5) - 2.0F, static_cast<float>(index % 3), 0.5F * static_cast<float>(index)};
        particle.size = 0.25F + 0.125F * static_cast<float>(index % 4);
        particle.rotation = 0.3F * static_cast<float>(index);
        particle.texcoords = {0.25F * static_cast<float>(index % 4), 0.5F, 0.25F, 0.5F};
        particle.color = {0.1F * static_cast<float>(index % 10), 0.5F, 1.0F, 0.75F};
    }
    live[9].position.y = std::numeric_limits<float>::quiet_NaN();  // skipped by both builders
    live[11].rotation = std::numeric_limits<float>::infinity();     // refused by both builders
    return live;
}

// Whether every row of `rows`, expanded, is the matching quad of `quads`: same count, same order, positions within
// float rounding, UVs and colours exact.
bool rows_reproduce_quads(const particles::VertexStream& rows, const particles::VertexStream& quads,
    const particles::CameraFrame& camera) {
    if (rows.rows.size() != quads.quads || quads.vertices.size() != quads.quads * 4) return false;
    for (std::size_t index = 0; index < rows.rows.size(); ++index) {
        const auto& row = rows.rows[index];
        const particles::Vec3 axis_x = row.world_plane ? particles::Vec3{1, 0, 0} : camera.right;
        const particles::Vec3 axis_y = row.world_plane ? particles::Vec3{0, 1, 0} : camera.up;
        const auto corners = expand(row, axis_x, axis_y);
        for (std::size_t corner = 0; corner < 4; ++corner) {
            const auto& vertex = quads.vertices[index * 4 + corner];
            const particles::Vec3 delta = minus(corners[corner].position, vertex.position);
            if (std::fabs(delta.x) > 1.0e-5F || std::fabs(delta.y) > 1.0e-5F || std::fabs(delta.z) > 1.0e-5F) return false;
            if (corners[corner].u != vertex.u || corners[corner].v != vertex.v) return false;
            if (row.color.x != vertex.color.x || row.color.y != vertex.color.y || row.color.z != vertex.color.z
                || row.color.w != vertex.color.w) return false;
        }
    }
    return true;
}

} // namespace

void test_instanced_rows_match_quads() {
    // For every plan build_rows accepts, each row carries exactly the inputs append_quad uses: expanded with the
    // documented corner rule it is the quad build_stream draws, in the same order, with the same particles skipped.
    const auto live = varied_particles();
    const auto camera = test_camera();
    std::size_t instanceable = 0, refused = 0;
    for (const std::uint32_t renderer : {22U, 28U, 52U}) {
        for (const std::uint32_t blend : {0U, 1U, 2U, 3U, 7U}) {
            for (const bool sorted : {false, true}) {
                for (const bool slot_order : {false, true}) {
                    for (const bool world : {false, true}) {
                        auto source = drawable_emitter();
                        source.renderer_id = renderer;
                        source.blend_mode = blend;
                        source.depth_sort = sorted;
                        source.legacy_slot_order = slot_order;
                        source.world_oriented = world;
                        const auto plan = particles::plan_emitter(source, 1);
                        particles::VertexStream rows, quads;
                        particles::build_rows(plan, live, camera, rows);
                        particles::build_stream(plan, live, camera, quads);
                        if (!particles::instanceable_plan(plan)) {
                            ++refused;
                            expect(rows.rows.empty() && rows.vertices.empty() && !rows.has_geometry(),
                                "build_rows writes nothing for a plan that is not instanceable");
                            continue;
                        }
                        ++instanceable;
                        expect(rows.vertices.empty() && rows.indices.empty() && rows.instanced_rows == rows.rows.size(),
                            "an instanced stream carries rows only");
                        expect(!rows.rows.empty() && rows_reproduce_quads(rows, quads, camera),
                            "every row expands to the quad build_stream draws, in the same order");
                        // The kept bounds hold every corner the rows expand to.
                        bool inside = rows.bounds_valid;
                        for (const auto& vertex : quads.vertices) {
                            inside = inside && vertex.position.x >= rows.bounds_min.x - 1.0e-5F
                                && vertex.position.y >= rows.bounds_min.y - 1.0e-5F && vertex.position.z >= rows.bounds_min.z - 1.0e-5F
                                && vertex.position.x <= rows.bounds_max.x + 1.0e-5F && vertex.position.y <= rows.bounds_max.y + 1.0e-5F
                                && vertex.position.z <= rows.bounds_max.z + 1.0e-5F;
                        }
                        expect(inside, "instanced stream bounds hold every expanded corner");
                    }
                }
            }
        }
    }
    expect(instanceable != 0 && refused != 0, "the matrix covers instanceable and refused plans");

    // Control: the comparison fails when a row is moved.
    auto source = drawable_emitter();
    const auto plan = particles::plan_emitter(source, 1);
    particles::VertexStream rows, quads;
    particles::build_rows(plan, live, camera, rows);
    particles::build_stream(plan, live, camera, quads);
    expect(particles::instanceable_plan(plan) && rows_reproduce_quads(rows, quads, camera), "control baseline matches");
    rows.rows.front().position.x += 0.01F;
    expect(!rows_reproduce_quads(rows, quads, camera), "control: a moved row no longer matches its quad");
}

void test_instanced_plan_refusals() {
    // Kites, native triangles, heat and blends other than additive and alpha keep the quad path.
    auto kite = drawable_emitter(); kite.renderer_id = 52;
    expect(!particles::instanceable_plan(particles::plan_emitter(kite, 0)), "kites keep the quad path");
    auto triangles = drawable_emitter(); triangles.primitive_mode = 0;
    expect(!particles::instanceable_plan(particles::plan_emitter(triangles, 0)), "native triangles keep the quad path");
    auto unsupported = drawable_emitter(); unsupported.blend_mode = 7;
    expect(!particles::instanceable_plan(particles::plan_emitter(unsupported, 0)), "unsupported blends keep the quad path");
    particles::EmitterRenderPlan hand_built;
    expect(!particles::instanceable_plan(hand_built), "an undrawable plan is not instanceable");
    expect(particles::instanceable_plan(particles::plan_emitter(drawable_emitter(), 0)),
        "an ordinary billboard is instanceable (control)");
}

void test_instanced_stream_bookkeeping() {
    const auto live = varied_particles();
    const auto plan = particles::plan_emitter(drawable_emitter(), 1);
    particles::VertexStream stream;
    expect(!stream.has_geometry(), "an empty stream has no geometry");
    const auto empty_hash = particles::stream_hash(stream);
    particles::build_rows(plan, live, test_camera(), stream);
    expect(stream.has_geometry() && stream.indices.empty(), "a stream of rows has geometry without indices");
    const auto full_hash = particles::stream_hash(stream);
    expect(full_hash != empty_hash, "rows change the stream hash");
    auto moved = stream;
    moved.rows.back().rotation += 0.5F;
    expect(particles::stream_hash(moved) != full_hash, "every row field reaches the stream hash");
    stream.clear();
    expect(!stream.has_geometry() && stream.rows.empty() && stream.instanced_rows == 0 && !stream.bounds_valid,
        "clear() drops the rows");
    expect(particles::stream_hash(stream) == empty_hash, "a cleared stream hashes as an empty one");
}

namespace {

// Runs each task on its own thread, `width` at a time.
class ThreadExecutor final : public particles::StepExecutor {
public:
    explicit ThreadExecutor(const std::size_t width) : width_(width) {}
    bool run(const std::size_t count, const std::function<void(std::size_t)>& task) const override {
        for (std::size_t first = 0; first < count; first += width_) {
            std::vector<std::thread> threads;
            for (std::size_t index = first; index < std::min(count, first + width_); ++index)
                threads.emplace_back([&task, index] { task(index); });
            for (auto& thread : threads) thread.join();
        }
        return true;
    }
    std::size_t participants() const noexcept override { return width_; }
private:
    std::size_t width_;
};
// Claims several participants and then runs nothing: the packer must repeat the pass itself.
class FailingExecutor final : public particles::StepExecutor {
public:
    bool run(std::size_t, const std::function<void(std::size_t)>&) const override { return false; }
    std::size_t participants() const noexcept override { return 4; }
};

struct SyntheticSource final {
    std::vector<std::vector<packing::Row>> emitters;
    std::vector<std::uint32_t> batches;
    std::size_t emitter_count() const { return emitters.size(); }
    std::uint32_t batch_of(const std::size_t emitter) const { return batches[emitter]; }
    std::size_t count(const std::size_t emitter) const { return emitters[emitter].size(); }
    void write(const std::size_t emitter, packing::Row* out, packing::Bounds& bounds) const {
        for (const auto& row : emitters[emitter]) {
            *out++ = row;
            packing::include_row(bounds, row);
        }
    }
};

SyntheticSource synthetic_source() {
    SyntheticSource source;
    std::uint32_t state = 12345;
    const auto next = [&state] { state = state * 1664525U + 1013904223U; return static_cast<float>(state >> 8) / 16777216.0F; };
    for (std::size_t emitter = 0; emitter < 300; ++emitter) {
        const std::size_t count = emitter % 11 == 0 ? 0 : 1 + emitter % 23;
        std::vector<packing::Row> rows(count);
        const float centre[3] = {next() * 200.0F - 100.0F, next() * 200.0F - 100.0F, next() * 200.0F - 100.0F};
        for (std::size_t index = 0; index < count; ++index) {
            auto& row = rows[index];
            std::memset(&row, 0, sizeof row);
            row.r0[0] = centre[0] + next() * 4.0F; row.r0[1] = centre[1] + next() * 4.0F; row.r0[2] = centre[2] + next() * 4.0F;
            row.r0[3] = 0.5F + next();
            row.color[0] = static_cast<float>(emitter); row.color[1] = static_cast<float>(index);  // identity, for the checks
        }
        source.emitters.push_back(std::move(rows));
        source.batches.push_back(static_cast<std::uint32_t>(emitter % 3));
    }
    return source;
}

float squared_distance(const float point[3], const float eye[3]) {
    const float dx = point[0] - eye[0], dy = point[1] - eye[1], dz = point[2] - eye[2];
    return dx * dx + dy * dy + dz * dz;
}
bool farthest_first(const packing::Row* rows, const std::size_t count, const float eye[3]) {
    for (std::size_t index = 1; index < count; ++index)
        if (squared_distance(rows[index - 1].r0, eye) < squared_distance(rows[index].r0, eye)) return false;
    return true;
}

class VectorTarget final : public packing::RowTarget {
public:
    std::vector<std::vector<packing::Row>> storage{3};
    std::size_t calls{};
    packing::Row* rows(const std::size_t batch, const std::size_t count) override {
        ++calls;
        if (storage[batch].size() < count) storage[batch].resize(count);
        return storage[batch].data();
    }
};

std::vector<packing::Row> flatten(const packing::Packer& packer) {
    std::vector<packing::Row> out;
    for (const auto& batch : packer.batches()) out.insert(out.end(), batch.data, batch.data + batch.count);
    return out;
}

} // namespace

void test_instance_packer() {
    const auto source = synthetic_source();
    const std::vector<packing::BatchSpec> specs{{false, false}, {true, false}, {false, true}};
    const float eye[3] = {10.0F, -40.0F, 25.0F};

    packing::Packer serial;
    serial.pack(source, specs, eye);
    const auto reference = flatten(serial);
    std::size_t expected_rows = 0;
    for (const auto& rows : source.emitters) expected_rows += rows.size();
    expect(serial.total_rows() == expected_rows && reference.size() == expected_rows, "every row is packed once");

    // Batch 0: emitter order, each emitter's rows in writer order.
    {
        std::vector<packing::Row> in_order;
        for (std::size_t emitter = 0; emitter < source.emitters.size(); ++emitter)
            if (source.batches[emitter] == 0) in_order.insert(in_order.end(), source.emitters[emitter].begin(), source.emitters[emitter].end());
        const auto& batch = serial.batches()[0];
        expect(batch.count == in_order.size() && std::memcmp(batch.data, in_order.data(), in_order.size() * sizeof(packing::Row)) == 0,
            "an unsorted batch keeps emitter order");
    }
    // Batch 1: every row farthest first.
    expect(farthest_first(serial.batches()[1].data, serial.batches()[1].count, eye), "a row-sorted batch is farthest first");
    // Batch 2: emitter blocks contiguous, in writer order, farthest block first by bounds centre.
    {
        const auto& batch = serial.batches()[2];
        bool blocks = true;
        float previous = std::numeric_limits<float>::max();
        for (std::size_t row = 0; row < batch.count;) {
            const float emitter = batch.data[row].color[0];
            const auto& written = source.emitters[static_cast<std::size_t>(emitter)];
            packing::Bounds box;
            for (std::size_t index = 0; index < written.size(); ++index) {
                blocks = blocks && row + index < batch.count && batch.data[row + index].color[0] == emitter
                    && batch.data[row + index].color[1] == static_cast<float>(index);
                packing::include_row(box, written[index]);
            }
            const float centre[3] = {0.5F * (box.min[0] + box.max[0]), 0.5F * (box.min[1] + box.max[1]), 0.5F * (box.min[2] + box.max[2])};
            const float distance = squared_distance(centre, eye);
            blocks = blocks && distance <= previous;
            previous = distance;
            row += written.size();
        }
        expect(blocks, "an emitter-sorted batch keeps each emitter's rows together, farthest emitter first");
    }
    // Bounds hold every row's sphere.
    for (const auto& batch : serial.batches()) {
        bool held = batch.bounds.valid();
        for (std::size_t row = 0; row < batch.count; ++row)
            for (int axis = 0; axis < 3; ++axis)
                held = held && batch.data[row].r0[axis] - batch.data[row].r0[3] >= batch.bounds.min[axis]
                    && batch.data[row].r0[axis] + batch.data[row].r0[3] <= batch.bounds.max[axis];
        expect(held, "batch bounds hold every packed quad");
    }

    // The same bytes on any executor, with a failed run repeated, into a RowTarget, and on a reused packer.
    for (const std::size_t width : {1U, 2U, 4U, 8U}) {
        ThreadExecutor executor(width);
        packing::Packer packer;
        packer.pack(source, specs, eye, &executor);
        const auto packed = flatten(packer);
        expect(packed.size() == reference.size() && std::memcmp(packed.data(), reference.data(), packed.size() * sizeof(packing::Row)) == 0,
            "packing is byte-identical for any number of executor threads");
    }
    {
        FailingExecutor executor;
        packing::Packer packer;
        packer.pack(source, specs, eye, &executor);
        const auto packed = flatten(packer);
        expect(packed.size() == reference.size() && std::memcmp(packed.data(), reference.data(), packed.size() * sizeof(packing::Row)) == 0,
            "a run the executor could not complete is repeated on the caller with the same result");
    }
    {
        ThreadExecutor executor(4);
        VectorTarget target;
        packing::Packer packer;
        packer.pack(source, specs, eye, &executor, &target);
        const auto packed = flatten(packer);
        expect(target.calls == 3 && packer.batches()[0].data == target.storage[0].data()
            && std::memcmp(packed.data(), reference.data(), packed.size() * sizeof(packing::Row)) == 0,
            "a RowTarget receives the final rows of every batch");
    }
    {
        packing::Packer reused;
        auto shifted = source;
        shifted.emitters[5].clear();
        reused.pack(shifted, specs, eye);
        reused.pack(source, specs, eye);
        const auto packed = flatten(reused);
        expect(std::memcmp(packed.data(), reference.data(), packed.size() * sizeof(packing::Row)) == 0,
            "a reused packer gives the same rows as a fresh one");
    }
    // Control: the order check rejects a nearest-first batch.
    std::vector<packing::Row> reversed(serial.batches()[1].data, serial.batches()[1].data + serial.batches()[1].count);
    std::reverse(reversed.begin(), reversed.end());
    expect(reversed.size() > 1 && !farthest_first(reversed.data(), reversed.size(), eye), "control: nearest-first fails the order check");
}

} // namespace particle_render_contracts
