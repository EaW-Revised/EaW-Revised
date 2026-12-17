// Instanced particles: the rows build_rows writes, the stream bookkeeping around them, and the packer that gathers them
// into one buffer per batch (instance_packer.hpp). Synthetic particles only.

#include "render_test_support.hpp"
#include "../../../src/presentation/particles/render_internal.hpp"

#include "eawr/presentation/particles/instance_packer.hpp"

#include <cstring>
#include <memory>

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

// A positive proof must agree with the builder. An inconclusive result can still draw.
void check_geometry_guarantees() {
    enum class Result { guaranteed, fallback, empty };
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float largest = std::numeric_limits<float>::max();
    for (const bool rows : {false, true}) {
        auto plan = particles::plan_emitter(drawable_emitter(), 0);
        auto camera = test_camera();
        std::array<particles::Particle, 1> live{};
        auto& particle = live.front();
        particle.emitter_index = 0;
        particle.draw_eligible = true;
        particle.color = {1, 1, 1, 0};
        particle.texcoords = {0, 0, 1, 1};
        particle.rotation = 0.3F;
        particle.size = 0.0F;
        const auto check = [&](const Result expected, const char* message) {
            const bool proof = particles::render_detail::guarantees_geometry(plan, particle, camera, rows);
            particles::VertexStream stream;
            if (rows) particles::build_rows(plan, live, camera, stream, nullptr, 0.0F);
            else particles::build_stream(plan, live, camera, stream, nullptr, 0.0F);
            expect(proof == (expected == Result::guaranteed) && stream.has_geometry() == (expected != Result::empty),
                message);
        };
        check(Result::guaranteed, "zero size, alpha and brightness still produce geometry");
        particle.size = 1.0F;
        particle.draw_eligible = false;
        check(Result::empty, "a masked particle cannot prove geometry");
        particle.draw_eligible = true;
        particle.emitter_index = 1;
        check(Result::empty, "a particle from another emitter cannot prove geometry");
        particle.emitter_index = 0;
        particle.texcoords = {largest, 0, largest, 1};
        check(Result::empty, "finite UV inputs can overflow at the far corner");
        particle.texcoords = {0, 0, 1, 1};
        particle.position.x = largest / 16.0F;
        check(Result::fallback, "large finite coordinates can draw outside the proof range");
        particle.position.x = 0.0F;
        plan.sort_particles = plan.depth_test = true;
        camera.position.x = nan;
        check(Result::empty, "an invalid eye rejects depth-sorted geometry");
        plan.depth_test = false;
        check(Result::guaranteed, "without depth testing the eye is unused");
        camera.right.x = nan;
        check(Result::empty, "a billboard needs finite camera axes");
        plan.world_plane = true;
        check(Result::guaranteed, "world-plane geometry ignores camera axes");
        plan.world_plane = false;
        camera = test_camera();
        plan.triangles = true;
        check(rows ? Result::empty : Result::guaranteed, "triangles prove vertex geometry only");
        plan.triangles = false;
        plan.kite_geometry = plan.legacy_kite_motion = true;
        particle.motion_velocity = {};
        check(rows ? Result::empty : Result::fallback, "even a stationary kite needs the full builder");
    }
}

} // namespace

void test_instanced_rows_match_quads() {
    check_geometry_guarantees();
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
    // Kites, native triangles, heat and every blend but additive keep the quad path. Alpha stays per emitter so that
    // different textures still interleave by distance.
    auto alpha = drawable_emitter(); alpha.blend_mode = 2;
    const auto alpha_plan = particles::plan_emitter(alpha, 0);
    expect(alpha_plan.blend == particles::Blend::alpha && !particles::instanceable_plan(alpha_plan),
        "alpha blends keep the quad path");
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
    expect(stream.maximum_alpha == 0.0F, "clear also resets the peak alpha");

    // Invalid geometry must not contribute the brightest particle to the reported peak.
    auto sample = live;
    sample[11].color.w = 1.0F;  // nonfinite rotation
    for (const float brightness : {0.0F, 0.2F, 1.25F, 2.0F}) {
        particles::VertexStream rows, quads;
        particles::build_rows(plan, sample, test_camera(), rows, nullptr, brightness);
        particles::build_stream(plan, sample, test_camera(), quads, nullptr, brightness);
        const float peak = std::min(255.0F, std::trunc(0.75F * 255 * brightness)) / 255;
        expect(!rows.rows.empty() && rows_reproduce_quads(rows, quads, test_camera())
            && rows.maximum_alpha == peak && quads.maximum_alpha == peak && rows.rows.front().color.w == peak,
            "rows and quads agree on byte brightness and peak alpha after skipping invalid particles");
    }

    // One id is reused with a different representation after its owner is retired.
    struct SwitchingBackend final : particles::RenderBackend {
        std::uint64_t create_emitter(const particles::EmitterRenderPlan&) override { return 1; }
        bool instanced(std::uint64_t) const noexcept override { ++queries; return use_rows; }
        void update_emitter(std::uint64_t, const particles::VertexStream& value) override {
            row_capacity = value.rows.capacity();
            vertex_capacity = value.vertices.capacity();
            index_capacity = value.indices.capacity();
            last = value;
        }
        std::size_t row_capacity{}, vertex_capacity{}, index_capacity{};
        void destroy_emitter(std::uint64_t) override { last.clear(); }
        mutable std::size_t queries{};
        bool use_rows{};
        particles::VertexStream last;
    } backend;
    particles::EffectRegistry registry(backend);
    auto system = std::make_shared<particles::SystemDefinition>();
    system->emitters.push_back(spray_emitter());
    for (const bool use_rows : {true, false}) {
        backend.use_rows = use_rows;
        backend.queries = 0;
        const auto single = registry.spawn(*system, 42, 128);
        expect(bool(single), "spawn a single-generation emitter");
        if (!single) return;
        const auto count = registry.emitter_capacities(single.value()).front().reserved;
        const auto frame = registry.advance(single.value(), 0.1F, test_camera());
        expect(frame && backend.queries == 1 && count && backend.last.has_geometry()
            && (use_rows
                ? backend.row_capacity >= count && !backend.vertex_capacity && !backend.index_capacity
                : !backend.row_capacity && backend.vertex_capacity >= 4 * count && backend.index_capacity >= 6 * count),
            "single-generation streams reserve only their actual backend representation");
        expect(bool(registry.release(single.value())), "retire the single-generation emitter");

        backend.queries = 0;
        const auto effect = registry.spawn_authored(system, 42);
        expect(effect && (use_rows || effect.reused), "second generation reuses CPU storage");
        if (!effect) return;
        expect(bool(registry.set_brightness(effect.handle, 0.2F)), "dim the emitter");
        for (int frame = 0; frame < 3; ++frame) {
            const auto stats = registry.advance(effect.handle, 0.1F, test_camera());
            const auto& submitted = backend.last;
            expect(stats && !stats.value().emitters.empty() && submitted.has_geometry()
                && (use_rows ? !submitted.rows.empty() : !submitted.vertices.empty())
                && stats.value().emitters[0].particles == stats.value().particles
                && stats.value().emitters[0].maximum_alpha == submitted.maximum_alpha
                && stats.value().emitters[0].hash == particles::stream_hash(submitted),
                "each generation submits its own layout and reports the submitted content");
        }
        expect(backend.queries == 1, "the resource format is queried once per acquisition");
        expect(bool(registry.release(effect.handle)), "retire the current resource");
    }
}

namespace {

// Runs each task on its own thread, `width` at a time.
class ThreadExecutor final : public particles::StepExecutor {
public:
    explicit ThreadExecutor(const std::size_t width) : width_(width) {}
    bool run(const std::size_t count, const std::function<void(std::size_t)>& task) const override {
        ++dispatches;
        for (std::size_t first = 0; first < count; first += width_) {
            std::vector<std::thread> threads;
            for (std::size_t index = first; index < std::min(count, first + width_); ++index)
                threads.emplace_back([&task, index] { task(index); });
            for (auto& thread : threads) thread.join();
        }
        return true;
    }
    std::size_t participants() const noexcept override { return width_; }
    mutable std::size_t dispatches{};
private:
    std::size_t width_;
};
// Reject the pass before any writes or after the first slice. Both require a complete caller retry.
class FailingExecutor final : public particles::StepExecutor {
public:
    explicit FailingExecutor(const bool partial) : partial_(partial) {}
    bool run(const std::size_t count, const std::function<void(std::size_t)>& task) const override {
        ++dispatches;
        if (partial_ && count > 1) task(0);
        return false;
    }
    std::size_t participants() const noexcept override { return 4; }
    mutable std::size_t dispatches{};
private:
    bool partial_;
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
    constexpr std::size_t batch_count = 3;

    packing::Packer serial;
    serial.pack(source, batch_count);
    const auto reference = flatten(serial);
    std::size_t expected_rows = 0;
    for (const auto& rows : source.emitters) expected_rows += rows.size();
    expect(serial.total_rows() == expected_rows && reference.size() == expected_rows, "every row is packed once");

    // Every batch: emitter order, each emitter's rows in writer order.
    for (std::size_t index = 0; index < batch_count; ++index) {
        std::vector<packing::Row> in_order;
        for (std::size_t emitter = 0; emitter < source.emitters.size(); ++emitter)
            if (source.batches[emitter] == index)
                in_order.insert(in_order.end(), source.emitters[emitter].begin(), source.emitters[emitter].end());
        const auto& batch = serial.batches()[index];
        expect(batch.count == in_order.size() && std::memcmp(batch.data, in_order.data(), in_order.size() * sizeof(packing::Row)) == 0,
            "a batch keeps emitter order");
    }
    // Bounds hold every row's quad.
    for (const auto& batch : serial.batches()) {
        bool held = batch.bounds.valid();
        for (std::size_t row = 0; row < batch.count; ++row)
            for (int axis = 0; axis < 3; ++axis)
                held = held && batch.data[row].r0[axis] - batch.data[row].r0[3] >= batch.bounds.min[axis]
                    && batch.data[row].r0[axis] + batch.data[row].r0[3] <= batch.bounds.max[axis];
        expect(held, "batch bounds hold every packed quad");
    }

    const auto matches = [&serial](const packing::Packer& packer) {
        if (packer.batches().size() != serial.batches().size()) return false;
        for (std::size_t index = 0; index < serial.batches().size(); ++index) {
            const auto& expected = serial.batches()[index];
            const auto& actual = packer.batches()[index];
            if (actual.count != expected.count ||
                std::memcmp(actual.bounds.min, expected.bounds.min, sizeof(expected.bounds.min)) != 0 ||
                std::memcmp(actual.bounds.max, expected.bounds.max, sizeof(expected.bounds.max)) != 0 ||
                (actual.count != 0 && std::memcmp(actual.data, expected.data, actual.count * sizeof(packing::Row)) != 0))
                return false;
        }
        return true;
    };
    // The same bytes on any executor, with a failed run repeated, into a RowTarget, and on a reused packer.
    for (const std::size_t width : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        ThreadExecutor executor(width);
        packing::Packer packer;
        packer.pack(source, batch_count, &executor);
        expect(executor.dispatches == (width == 1 ? 0U : 1U), "only parallel row writes dispatch worker tasks");
        expect(matches(packer), "ordered rows and bounds are byte-identical for any number of executor threads");
    }
    for (const bool partial : {false, true}) {
        FailingExecutor executor(partial);
        packing::Packer packer;
        packer.pack(source, batch_count, &executor);
        expect(executor.dispatches == 1 && matches(packer),
            "caller retry preserves every batch's rows and bounds after a rejected or partial dispatch");
    }
    {
        ThreadExecutor executor(4);
        VectorTarget target;
        packing::Packer packer;
        packer.pack(source, batch_count, &executor, &target);
        expect(executor.dispatches == 1 && target.calls == 3
            && packer.batches()[0].data == target.storage[0].data() && matches(packer),
            "one dispatch fills a RowTarget in order with the same bounds");
        packer.pack(SyntheticSource{}, batch_count, &executor, &target);
        expect(executor.dispatches == 1 && target.calls == 3 && packer.total_rows() == 0
            && std::none_of(packer.batches().begin(), packer.batches().end(),
                [](const auto& batch) { return batch.bounds.valid() || batch.data != nullptr; }),
            "an empty frame resets the previous batches without dispatching or requesting buffers");
    }
    {
        // A packer reused for fewer batches (only the changed groups of a frame) leaves no stale rows behind.
        packing::Packer reused;
        reused.pack(source, batch_count);
        SyntheticSource one;
        one.emitters.push_back(source.emitters[1]);
        one.batches.push_back(0);
        reused.pack(one, 1);
        expect(reused.total_rows() == one.emitters.front().size(), "a reused packer holds only the last frame's rows");
        reused.pack(source, batch_count);
        expect(matches(reused), "a reused packer gives the same rows as a fresh one");
    }
    // Control: the comparison rejects a changed row.
    auto changed = source;
    changed.emitters[1].front().r0[0] += 1.0F;
    packing::Packer other;
    other.pack(changed, batch_count);
    expect(!matches(other), "control: a moved row changes the packed bytes");
}

} // namespace particle_render_contracts
