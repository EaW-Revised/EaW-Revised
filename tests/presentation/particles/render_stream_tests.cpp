#include "render_test_support.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"
#include "../../../apps/viewer/src/galactic/corruption_budget.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

// #439: counts every global allocation of this test binary, so a test can prove a hot path
// allocates nothing.
namespace {
std::atomic<std::size_t> global_allocations{0};
std::atomic<bool> refuse_large_allocations{false};  // as if memory had run out, for 4 KiB and more
std::atomic<int> allocations_to_refusal{0};  // counts allocations of 1 KiB and more down; the one that reaches 0 fails, once
} // namespace

// GCC flags free() in a replaced operator delete as mismatched with new, though the replaced new
// allocates with malloc.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void* operator new(const std::size_t size) {
    global_allocations.fetch_add(1, std::memory_order_relaxed);
    if (size >= 4096 && refuse_large_allocations.load(std::memory_order_relaxed)) throw std::bad_alloc();
    if (size >= 1024 && allocations_to_refusal.load(std::memory_order_relaxed) > 0
        && allocations_to_refusal.fetch_sub(1, std::memory_order_relaxed) == 1) throw std::bad_alloc();
    if (void* const memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* const memory) noexcept { std::free(memory); }
void operator delete(void* const memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace particle_render_contracts {
namespace {
// Short-lived parents whose sparks live on: past the storage made for them, below the reserve.
particles::SystemDefinition growing_system() {
    auto parents = drawable_emitter();
    parents.particles_per_interval = 10; parents.spawn_interval = 1; parents.stop_time = 0; parents.lifetime = 0.1F;
    auto sparks = drawable_emitter();
    sparks.creator_id = 40; sparks.parent_emitter = 0; sparks.bursting = true; sparks.particles_per_interval = 5;
    sparks.spawn_interval = 0.05F; sparks.stop_time = 0.05F; sparks.lifetime = 10;
    sparks.velocity.shape = particles::Shape::sphere; sparks.velocity.radius_max = 3;
    particles::SystemDefinition system;
    system.emitters = {parents, sparks};
    return system;
}
}

void test_growth_without_memory_turns_births_away() {
    const auto system = growing_system();
    particles::CpuSystem cpu(system, 3, particles::authored_request(system), std::nullopt, particles::ParticleStorage::needed);
    std::size_t before = 0, dropped = 0, spawned = 0;
    refuse_large_allocations = true;
    for (int tick = 0; tick < 150; ++tick) dropped += cpu.advance(1.0F / 30.0F).dropped_at_capacity;
    refuse_large_allocations = false;
    before = cpu.particles().size();
    expect(dropped > 0 && before > 0, "without memory a birth is turned away as at the full reserve");
    for (int tick = 0; tick < 60; ++tick) {
        const auto stats = cpu.advance(1.0F / 30.0F);
        spawned += stats.spawned;
        expect(stats.dropped_at_capacity == 0, "with memory again no birth is turned away");
    }
    expect(spawned > 0 && cpu.particles().size() > before, "the effect goes on");
}

// Every single allocation of every frame fails once, in the particles or in the draw buffers of any emitter. When only the
// draw buffers failed, the frame shows the last complete picture (nothing, in the first frame) and the next one is right again.
// The first frame also makes the buffers of the sparks, before there is one.
void test_draw_growth_without_memory_keeps_the_last_frame() {
    struct QuietBackend final : particles::RenderBackend {
        std::uint64_t create_emitter(const particles::EmitterRenderPlan&) override { return ++next; }
        void update_emitter(std::uint64_t, const particles::VertexStream&) override {}
        void destroy_emitter(std::uint64_t) override {}
        std::uint64_t next{};
    };
    constexpr std::size_t frames = 48;
    struct Frame final { std::uint64_t hash{}; std::size_t particles{}, dropped{}, drawn{}; };
    bool threw = false;
    // Plays the effect; allocation `nth` of frame `at` fails. True when that frame had so many.
    const auto play = [&](std::vector<Frame>& out, const std::size_t at, const int nth) {
        QuietBackend backend;
        particles::EffectRegistry registry(backend);
        registry.set_storage(particles::ParticleStorage::needed);
        const auto system = growing_system();
        const auto handle = registry.spawn(system, 3, particles::authored_request(system)).value();
        bool failed = false;
        for (std::size_t frame = 0; frame < frames; ++frame) {
            if (frame == at) allocations_to_refusal = nth;
            try {
                const auto stats = registry.advance(handle, 1.0F / 30.0F, test_camera());
                if (frame == at) { failed = nth > 0 && allocations_to_refusal == 0; allocations_to_refusal = 0; }
                out[frame] = {stats.value().hash, stats.value().particles, stats.value().advance.dropped_at_capacity, 0};
                for (const auto& emitter : stats.value().emitters) out[frame].drawn += emitter.quads;
            } catch (const std::bad_alloc&) {
                allocations_to_refusal = 0;
                threw = true;
                return false;
            }
        }
        return failed;
    };
    std::vector<Frame> right(frames), seen(frames);
    static_cast<void>(play(right, frames, 0));
    std::size_t draw_failures = 0, birth_failures = 0, first_frame = 0;
    bool kept = true, recovered = true;
    for (std::size_t frame = 0; frame + 1 < frames; ++frame) {
        for (int nth = 1; play(seen, frame, nth); ++nth) {
            if (seen[frame].dropped != right[frame].dropped) { ++birth_failures; continue; }
            ++draw_failures;
            if (frame == 0) ++first_frame;
            kept = kept && seen[frame].particles == right[frame].particles
                && (frame == 0 ? seen[0].drawn == 0 && right[0].drawn > 0 : seen[frame].hash == seen[frame - 1].hash);
            recovered = recovered && seen[frame + 1].hash == right[frame + 1].hash;
        }
    }
    expect(!threw, "a draw buffer that cannot grow does not throw out of the registry");
    expect(first_frame > 1 && draw_failures > first_frame && birth_failures > 0, "both the particles and the draw buffers met a failed allocation");
    expect(kept, "the frame without room shows the last complete one, whatever emitter lacked it");
    expect(recovered, "the next frame shows what it would have shown");
}

void test_growth_stops_at_the_reserve() {
    // The storage starts just below the reserve of 53 particles; half as much again would be past it.
    const auto system = growing_system();
    particles::CpuSystem full(system, 3, 53), needed(system, 3, 53, std::nullopt, particles::ParticleStorage::needed);
    const auto before = needed.reserved_memory_bytes();
    bool same = true;
    for (int tick = 0; tick < 150; ++tick) {
        const auto a = full.advance(1.0F / 30.0F), b = needed.advance(1.0F / 30.0F);
        same = same && a.spawned == b.spawned && a.dropped_at_capacity == b.dropped_at_capacity
            && full.particles().size() == needed.particles().size();
    }
    expect(same && needed.reserved_memory_bytes() > before, "the storage grew, and the births are the same");
    expect(needed.reserved_memory_bytes() <= full.reserved_memory_bytes(), "growing storage never takes more than the full reserve");
}

void test_needed_storage_matches_full_on_workers(const std::function<const particles::StepExecutor*(std::size_t)>& pool) {
    const auto play = [](const particles::ParticleStorage storage, const particles::StepExecutor* executor) {
        RecordingBackend backend;
        particles::EffectRegistry registry(backend);
        registry.set_storage(storage);
        registry.set_executor(executor);
        std::vector<particles::EffectHandle> handles;
        std::size_t reserved = 0;
        for (std::uint32_t index = 0; index < 24; ++index) {
            const auto system = index % 2 == 0 ? growing_system() : mixed_system();
            handles.push_back(registry.spawn(system, 40 + index, particles::authored_request(system)).value());
            reserved += registry.reserved_particles(handles.back());
        }
        std::vector<particles::EffectFrameStats> stats;
        std::vector<std::uint64_t> script{reserved};
        for (int frame = 0; frame < 120; ++frame) {
            expect(bool(registry.advance_all(handles, 1.0F / 30.0F, test_camera(), stats))
                && bool(registry.present_all(handles, test_camera())), "the storage batch runs");
            for (const auto& entry : stats) script.insert(script.end(), {entry.hash, entry.particles, entry.advance.dropped_at_capacity});
        }
        script.insert(script.end(), backend.record.begin(), backend.record.end());
        return script;
    };
    const auto full = play(particles::ParticleStorage::full, nullptr);
    expect(full == play(particles::ParticleStorage::needed, nullptr), "both storages draw the same streams");
    for (const std::size_t workers : {1U, 2U, 4U, 8U})
        expect(full == play(particles::ParticleStorage::needed, pool(workers)), "growing storage draws the same on 1, 2, 4 and 8 workers");
}

void test_corruption_actual_reservation_budget() {
    RecordingBackend backend;
    particles::EffectRegistry registry(backend);
    eawr::viewer::galactic::CorruptionParticleBudget budget;
    particles::SystemDefinition system;
    system.emitters.push_back(drawable_emitter());
    std::vector<particles::EffectHandle> handles;
    std::size_t expected{};
    for (std::uint32_t seed = 1; seed <= 129; ++seed) {
        auto spawned = budget.spawn(registry, system, seed);
        expect(spawned && spawned.value().has_value(), "more than 64 small corruption effects fit the owner budget");
        if (!spawned || !spawned.value()) break;
        handles.push_back(*spawned.value());
        const auto reserved = registry.reserved_particles(handles.back());
        expect(reserved > 0 && reserved < 4096, "small effect reserves its actual slots rather than its offered cap");
        expected += reserved;
    }
    expect(handles.size() == 129 && budget.used() == expected && budget.refused() == 0,
        "all 129 attachments or lines are admitted and charged by real reservation");
    for (const auto handle : handles) expect(bool(budget.release(registry, handle)), "budget releases live effect");
    expect(budget.used() == 0 && registry.live_effects() == 0 && registry.live_backend_resources() == 0,
        "owner teardown returns all slots and resources");
    eawr::viewer::galactic::CorruptionParticleBudget tiny(1);
    const auto first = tiny.spawn(registry, system, 1);
    const auto refused = tiny.spawn(registry, system, 2);
    expect(first && first.value() && refused && !refused.value() && tiny.used() == 1 && tiny.refused() == 1,
        "exhausted budget reports a refused effect without exceeding its limit");
    if (first && first.value()) expect(bool(tiny.release(registry, *first.value())), "release frees exhausted owner");
    tiny.begin_frame();
    const auto recovered = tiny.spawn(registry, system, 3);
    expect(recovered && recovered.value() && tiny.refused() == 0, "freed budget admits effects on the next frame");
    if (recovered && recovered.value()) expect(bool(tiny.release(registry, *recovered.value())), "recovered effect releases");
    particles::SystemDefinition dense;
    dense.version = particles::AloParticleVersion::legacy_v1;
    auto emitter = drawable_emitter();
    emitter.particles_per_interval = 1000;
    emitter.spawn_interval = 1;
    emitter.stop_time = 0;
    dense.emitters.push_back(emitter);
    const auto requested = particles::continuous_capacity(dense, 4096);
    const auto dense_spawn = budget.spawn(registry, dense, 77, requested);
    expect(dense_spawn && dense_spawn.value() && registry.reserved_particles(*dense_spawn.value()) > 4096,
        "a data-sized layer attachment can reserve more than the ordinary corruption cap");
    if (dense_spawn && dense_spawn.value()) expect(bool(budget.release(registry, *dense_spawn.value())),
        "a dense layer attachment releases its actual reservation");
    for (const bool leave : {false, true}) {
        system.leave_particles = leave;
        const auto spawned = budget.spawn(registry, system, 99);
        expect(spawned && spawned.value(), "one-shot lifetime fixture spawns");
        if (!spawned || !spawned.value()) continue;
        const auto handle = *spawned.value();
        const auto reserved = budget.used();
        const auto detached = budget.detach(registry, handle);
        expect(bool(detached), "one-shot expiry uses the registry detach contract");
        if (!detached) continue;
        if (detached.value() == particles::EffectDetachState::draining) {
            expect(budget.used() == reserved, "draining particles retain their charged reservation");
            expect(bool(budget.release(registry, handle)), "finished one-shot releases its drain reservation");
        }
        expect(budget.used() == 0 && registry.live_effects() == 0 && registry.live_backend_resources() == 0,
            "immediate and draining detach each return every budget slot and backend resource");
    }
}

// GOL-21: a burst of script attaches is created over several services, in order and without loss.
void test_script_particle_spawn_slices() {
    std::deque<int> waiting;
    for (int row = 0; row < 70; ++row) waiting.push_back(row);
    std::vector<int> created;
    std::vector<std::size_t> sizes;
    while (!waiting.empty()) {
        const std::size_t before = created.size();
        eawr::viewer::galactic::take_spawn_slice(waiting, created, eawr::viewer::galactic::script_particles_per_service,
            [](int) { return false; });
        sizes.push_back(created.size() - before);
    }
    expect(sizes == std::vector<std::size_t>{32, 32, 6}, "a burst is created in bounded slices");
    bool ordered = created.size() == 70;
    for (std::size_t row = 0; ordered && row < created.size(); ++row) ordered = created[row] == static_cast<int>(row);
    expect(ordered, "every waiting row is created once, oldest first");
    for (int row = 0; row < 140; ++row) waiting.push_back(row);
    created.clear();
    eawr::viewer::galactic::take_spawn_slice(waiting, created, eawr::viewer::galactic::script_particles_per_service,
        [](int row) { return row < 100; });
    expect(created.size() == 32 && created.front() == 100 && created.back() == 131 && waiting.size() == 8,
        "expired rows are dropped without using up the slice");
}

void test_legacy_sort_triangles_and_atlas() {
    // Interleaved system storage, ineligible slots and equal-distance ties:
    // partitioning by emitter must preserve every geometry bit and sort key.
    std::vector<particles::Particle> interleaved(48);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        auto& particle = interleaved[index];
        particle.id = index + 1;
        particle.emitter_index = index % 3;
        particle.draw_slot = (index * 7) % 17;
        particle.draw_eligible = index % 5 != 0;
        particle.position = {static_cast<float>(index % 4), 2, 0};
        particle.velocity = {1, 2, 0};
        particle.size = 1;
        particle.rotation = 0.2F;
    }
    interleaved[7].position.x = std::numeric_limits<float>::infinity();
    for (const auto renderer : {22U, 28U, 52U}) {
        for (const bool sorted : {false, true}) {
            for (const bool slot_order : {false, true}) {
                auto source = drawable_emitter();
                source.renderer_id = renderer;
                source.depth_sort = sorted;
                source.legacy_slot_order = slot_order;
                const auto selected_plan = particles::plan_emitter(source, 1);
                std::vector<const particles::Particle*> selected;
                for (const auto& particle : interleaved)
                    if (particle.emitter_index == 1 && particle.draw_eligible) selected.push_back(&particle);
                particles::VertexStream full, subset;
                particles::build_stream(selected_plan, interleaved, test_camera(), full);
                particles::build_stream_subset(selected_plan, selected, test_camera(), subset);
                expect(particles::stream_hash(full) == particles::stream_hash(subset)
                    && full.sort_candidates == subset.sort_candidates && full.quads == subset.quads
                    && full.triangles == subset.triangles
                    && std::bit_cast<std::array<float, 3>>(full.bounds_min) == std::bit_cast<std::array<float, 3>>(subset.bounds_min)
                    && std::bit_cast<std::array<float, 3>>(full.bounds_max) == std::bit_cast<std::array<float, 3>>(subset.bounds_max),
                    "emitter selection preserves interleaved geometry, invalid-slot filtering and sort ties");
                // #8471: the backend takes the kept bounds instead of measuring every vertex, so they must be the
                // exact per-vertex bounds whenever the flag is set.
                if (!full.vertices.empty()) {
                    particles::Vec3 low = full.vertices.front().position, high = low;
                    for (const auto& vertex : full.vertices) {
                        low = {std::min(low.x, vertex.position.x), std::min(low.y, vertex.position.y), std::min(low.z, vertex.position.z)};
                        high = {std::max(high.x, vertex.position.x), std::max(high.y, vertex.position.y), std::max(high.z, vertex.position.z)};
                    }
                    expect(full.bounds_valid
                        && std::bit_cast<std::array<float, 3>>(full.bounds_min) == std::bit_cast<std::array<float, 3>>(low)
                        && std::bit_cast<std::array<float, 3>>(full.bounds_max) == std::bit_cast<std::array<float, 3>>(high),
                        "kept stream bounds equal the exact bounds of the built vertices");
                }
                full.clear();
                expect(!full.bounds_valid, "a cleared stream carries no bounds");
            }
        }
    }
    LegacyEmitter authored; authored.depth_sort = true; authored.primitive = 0;
    const auto decoded = particles::load_alo(legacy_system({authored}), "sort-triangle.alo");
    expect(bool(decoded), "serialized sort/primitive fixture parses");
    if (!decoded) return;
    expect(decoded.value().emitters[0].depth_sort && decoded.value().emitters[0].primitive_mode == 0,
        "PS-31/32 preserve authored sort and triangle selection");
    expect(decoded.value().emitters[0].legacy_slot_order,
        "V1 decoding preserves primitive slot ordering independently of depth sorting");
    auto emitter = drawable_emitter(); emitter.depth_sort = true; emitter.blend_mode = 2;
    emitter.primitive_mode = 0;
    std::vector<particles::Particle> live(3);
    for (std::size_t index = 0; index < live.size(); ++index) {
        live[index].id = index + 1; live[index].size = 1;
        live[index].position = {static_cast<float>(index + 1), 0, 0};
    }
    const particles::CameraFrame camera{{0,0,0},{1,0,0},{0,1,0}};
    particles::VertexStream stream;
    stream.vertices.reserve(12); stream.indices.reserve(18); stream.sorted_particles.reserve(3);
    auto plan = particles::plan_emitter(emitter, 0);
    const auto before = global_allocations.load(std::memory_order_relaxed);
    particles::build_stream(plan, live, camera, stream);
    expect(global_allocations.load(std::memory_order_relaxed) == before,
        "preallocated triangle sorting performs no allocation");
    expect(stream.sort_candidates == 3 && stream.triangles == 3 && stream.quads == 0
        && stream.vertices.size() == 9 && stream.indices.size() == 9,
        "triangle topology has three vertices/indices per eligible particle");
    expect(close(stream.vertices[0].position.x, 3) && close(stream.vertices[3].position.x, 2)
        && close(stream.vertices[6].position.x, 1), "PS-32 alpha sorts farthest first by squared camera distance");
    expect(close(stream.vertices[0].position.y, -1) && close(stream.vertices[1].position.x, 2)
        && close(stream.vertices[2].position.x, 4) && close(stream.vertices[0].u, 0.5F)
        && close(stream.vertices[1].u, 1) && close(stream.vertices[2].u, 0),
        "PS-31 sourced triangle corner and UV layout");
    for (const auto blend : {0U, 2U, 11U}) {
        emitter.blend_mode = blend; emitter.disable_depth_test = false;
        expect(particles::plan_emitter(emitter, 0).sort_particles, "eligible authored blend requests sorting");
    }
    for (const bool ignore_depth : {false, true}) {
        emitter.blend_mode = ignore_depth ? 2U : 1U; emitter.disable_depth_test = ignore_depth;
        plan = particles::plan_emitter(emitter, 0); stream.clear();
        particles::build_stream(plan, live, camera, stream);
        expect(!plan.sort_particles && stream.sort_candidates == 0 && stream.sorted_particles.empty()
            && close(stream.vertices[0].position.x, 1), "additive and ignore-depth omit sorting and retain storage order");
    }
    emitter.legacy_slot_order = true; emitter.blend_mode = 2; emitter.disable_depth_test = true;
    live[0].draw_slot = 2; live[1].draw_slot = 0; live[2].draw_slot = 1;
    live[0].color = {1, 0.8F, 0.1F, 0.5F}; live[1].color = {0.5F, 0.5F, 0.5F, 0.5F};
    stream.clear();
    const auto slot_plan = particles::plan_emitter(emitter, 0);
    const auto slot_before = global_allocations.load(std::memory_order_relaxed);
    particles::build_stream(slot_plan, live, camera, stream);
    expect(global_allocations.load(std::memory_order_relaxed) == slot_before,
        "preallocated V1 alpha slot ordering performs no allocation");
    expect(stream.sort_candidates == 0 && close(stream.vertices[0].position.x, 1)
        && close(stream.vertices[3].position.x, 3) && close(stream.vertices[6].position.x, 2),
        "V1 ignore-depth alpha follows descending logical slots, including reused slots, rather than birth IDs");
    expect(close(stream.vertices[0].color.z, 0.1F) && close(stream.vertices[6].color.z, 0.5F),
        "slot ordering preserves authored vertex tint");
    emitter.legacy_slot_order = false;
    emitter.primitive_mode = 1; emitter.depth_sort = false; stream.clear();
    particles::build_stream(particles::plan_emitter(emitter, 0), live, camera, stream);
    expect(stream.quads == 3 && stream.triangles == 0 && stream.vertices.size() == 12 && stream.indices.size() == 18,
        "quad fixtures retain four vertices and six indices");
    emitter.primitive_mode = 99;
    expect(!particles::plan_emitter(emitter, 0).drawable, "unknown primitive selector fails closed");
    emitter.primitive_mode = 0; emitter.renderer_id = 52;
    expect(!particles::plan_emitter(emitter, 0).drawable,
        "triangle kite fails closed until its geometry is sourced");
    emitter.renderer_id = 22;
    emitter.primitive_mode = 1; emitter.texture_size = 10; emitter.uv_index = constant(8);
    particles::SystemDefinition system; system.emitters = {emitter};
    particles::CpuSystem cpu(system, 4, 32); static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
    expect(cpu.particles().size() == 1 && close(cpu.particles()[0].texcoords.x, 2.0F / 3)
        && close(cpu.particles()[0].texcoords.y, 2.0F / 3)
        && close(cpu.particles()[0].texcoords.z, 1.0F / 3), "PS-30 nonsquare atlas uses floor square root");
    // #9401: a UV index past the last cell wraps its row (the original samples wrap-addressed), so a
    // one-frame texture with index 2 (p_blink_small_green) draws the whole glow, not a clamped edge row.
    emitter.texture_size = 1; emitter.uv_index = constant(2);
    system.emitters = {emitter};
    particles::CpuSystem one_frame(system, 4, 32); static_cast<void>(one_frame.advance(std::numeric_limits<float>::min()));
    expect(one_frame.particles().size() == 1 && close(one_frame.particles()[0].texcoords.x, 0.0F)
        && close(one_frame.particles()[0].texcoords.y, 0.0F) && close(one_frame.particles()[0].texcoords.z, 1.0F)
        && close(one_frame.particles()[0].texcoords.w, 1.0F), "a one-frame texture draws whole whatever its index");
    emitter.texture_size = 4; emitter.uv_index = constant(6);
    system.emitters = {emitter};
    particles::CpuSystem wrapped(system, 4, 32); static_cast<void>(wrapped.advance(std::numeric_limits<float>::min()));
    expect(wrapped.particles().size() == 1 && close(wrapped.particles()[0].texcoords.x, 0.0F)
        && close(wrapped.particles()[0].texcoords.y, 0.5F), "an index past the last cell keeps its column and wraps its row");
}

void test_cpu_steady_state_allocates_nothing() {
    auto root = drawable_emitter(); root.spawn_interval = 1; root.particles_per_interval = 10;
    root.stop_time = 0; root.lifetime = 0.2F;
    auto trail = root; trail.creator_id = 39; trail.parent_emitter = 0; trail.lifetime = 0.5F;
    auto death = root; death.creator_id = 40; death.parent_emitter = 0;
    death.bursting = true; death.particles_per_interval = 3; death.spawn_interval = 2;
    particles::SystemDefinition system; system.emitters = {root, trail, death};
    particles::CpuSystem cpu(system, 9, 128);
    static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
    const auto* storage = cpu.particles().data();
    const auto before = global_allocations.load(std::memory_order_relaxed);
    for (int tick = 0; tick < 300; ++tick) static_cast<void>(cpu.advance(1.0F / 30));
    const auto after = global_allocations.load(std::memory_order_relaxed);
    expect(before == after && storage == cpu.particles().data(),
        "root/trail/death steady state allocates nothing after spawn reserves");
    auto mesh = mesh_system(particles::MeshSpawnMode::every_vertex);
    mesh.emitters[0].stop_time = 0; mesh.emitters[0].lifetime = 0.1F;
    particles::CpuSystem shuffled(mesh, 9, 16, test_mesh_binding());
    static_cast<void>(shuffled.advance(std::numeric_limits<float>::min()));
    const auto mesh_before = global_allocations.load(std::memory_order_relaxed);
    std::size_t admitted{};
    for (int tick = 0; tick < 300; ++tick) admitted += shuffled.advance(1.0F / 30).spawned;
    const auto mesh_after = global_allocations.load(std::memory_order_relaxed);
    expect(admitted > 0 && mesh_before == mesh_after,
        "PS-14 repeated full vertex shuffles and slot recycling allocate nothing");
}

void test_particle_detail_gates() {
    using particles::CpuSystem;
    using particles::SystemDefinition;
    SystemDefinition system;
    auto emitter = drawable_emitter();
    emitter.bursting = true;
    emitter.particles_per_interval = 17;
    system.emitters = {emitter};
    CpuSystem full(system, 43, 17);
    expect(full.advance(std::numeric_limits<float>::min()).spawned == 17, "detail fixture fills fixed slots");
    for (const float detail : {0.0F, 0.4F, 0.6F, 0.8F, 1.0F}) {
        expect(bool(full.set_detail({detail, 1})), "global detail accepted independently");
        const std::size_t k = static_cast<std::size_t>(std::ceil(17.0F * detail));
        std::size_t expected{};
        for (const auto& particle : full.particles()) {
            const bool eligible = (particle.draw_slot * 60659U + 60913U) % 17 < k;
            expect(particle.draw_eligible == eligible, "PS-35 slot mask equals sourced affine mask");
            expected += eligible ? 1U : 0U;
        }
        particles::VertexStream stream;
        particles::build_stream(particles::plan_emitter(emitter, 0), full.particles(), test_camera(), stream);
        expect(full.particles().size() == 17 && stream.quads == expected,
            "detail masks geometry without scaling births or allocation");
    }
    expect(!full.set_detail({std::numeric_limits<float>::quiet_NaN(), 1}), "NaN global detail rejected");
    expect(!full.set_detail({1, std::numeric_limits<float>::infinity()}), "infinite local LOD rejected");
    expect(bool(full.set_detail({2, -1})), "finite detail inputs clamp");
    expect(full.detail().global == 1 && full.detail().local == 0, "global and local clamp independently");

    system.emitters.assign(9, drawable_emitter());
    for (const float lod : {0.0F, 0.4999F, 0.5F, 0.5001F, 0.6999F, 0.7F, 0.7001F, 1.0F}) {
        CpuSystem cpu(system, 51, 64);
        expect(bool(cpu.set_detail({1, lod})), "boundary local LOD accepted");
        const std::size_t count = lod <= 0.5F ? 5U : lod <= 0.7F ? 7U : 9U;
        expect(cpu.advance(std::numeric_limits<float>::min()).spawned == count, "PS-36 exact first ceil(N * band) emitters");
        for (std::size_t index = 0; index < 9; ++index)
            expect(cpu.emitter_enabled(index) == (index < count), "local emitter admission independent of global detail");
    }
    CpuSystem live(system, 52, 64);
    expect(live.advance(std::numeric_limits<float>::min()).spawned == 9, "all emitters start at full LOD");
    expect(bool(live.set_detail({1, 0.5F})), "lower local LOD on existing particles");
    expect(live.advance(0.5F).killed == 0 && live.particles().size() == 9,
        "PS-37 disabled emitters keep their live particles");
    live.detach();
    expect(live.advance(10).killed == 9 && live.finished(), "below-LOD live particles still age and retire");

    // Disabled parent at the end propagates to an otherwise admitted child.
    auto child = drawable_emitter(); child.creator_id = 39; child.parent_emitter = 2;
    auto root = drawable_emitter(); root.lifetime = 0.1F;
    system.emitters = {child, drawable_emitter(), root};
    CpuSystem linked(system, 53, 64);
    expect(bool(linked.set_detail({1, 0.5F})) && !linked.emitter_enabled(0),
        "PS-36 disabled parent propagates across forward child links");
    expect(linked.advance(std::numeric_limits<float>::min()).spawned == 1, "disabled parent and propagated child reject births");

    child.parent_emitter = 0; child.spawn_interval = 1; child.particles_per_interval = 30; child.stop_time = 0;
    auto death = drawable_emitter(); death.creator_id = 40; death.parent_emitter = 0; death.bursting = true;
    system.emitters = {root, child, death};
    for (const float lod : {0.5F, 0.7F, 0.7001F, 1.0F}) {
        // This parent slot is draw-eligible in every local band under test, so
        // this contract isolates child permissions from the independent mask.
        CpuSystem cpu(system, 54, 17);
        expect(bool(cpu.set_detail({1, lod})), "child permissions configured");
        const auto born = cpu.advance(std::numeric_limits<float>::min());
        expect(born.spawned == (lod > 0.7F ? 2U : 1U), "trail births allowed only above 0.7");
        const auto retired = cpu.advance(0.11F);
        expect(retired.death_bursts == (lod > 0.5F ? 1U : 0U), "PS-22 death burst permission above 0.5");
    }
    CpuSystem invisible_parent(system, 55, 64);
    expect(bool(invisible_parent.set_detail({0, 1})), "hide parent by global draw mask");
    const auto hidden = invisible_parent.advance(std::numeric_limits<float>::min());
    expect(hidden.spawned == 1,
        "PS-37 draw-ineligible parent rejects continuous trail births while root still spawns");
    expect(invisible_parent.advance(0.11F).death_bursts == 1,
        "draw mask does not replace independent death-spawn permission");
    CpuSystem running_trail(system, 56, 64);
    expect(running_trail.advance(std::numeric_limits<float>::min()).child_instances_started == 1, "trail starts before lowering detail");
    expect(bool(running_trail.set_detail({0, 1})), "mask existing parent");
    expect(running_trail.advance(0.05F).spawned == 0, "existing continuous child observes current parent mask");
    expect(bool(running_trail.set_detail({1, 1})), "restore existing parent draw eligibility");
    expect(running_trail.advance(0.02F).spawned > 0,
        "dormant child link resumes while the original parent still lives");

    root.killer_id = 21; root.position.point.z = -1; root.lifetime = 10;
    system.emitters = {root};
    for (const float lod : {0.5F, 0.7F, 0.7001F}) {
        CpuSystem cpu(system, 57, 4);
        expect(bool(cpu.set_detail({1, lod})), "terrain permission configured");
        static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
        expect(cpu.advance(0.01F).killed == (lod > 0.7F ? 1U : 0U), "terrain collision disabled through 0.7");
    }
    auto mesh = mesh_system(particles::MeshSpawnMode::every_vertex);
    for (const bool weather : {false, true}) {
        mesh.emitters[0].weather = weather;
        CpuSystem cpu(mesh, 58, 17, test_mesh_binding());
        expect(bool(cpu.set_detail({0, 0})), "zero detail on every-vertex emitter");
        expect(cpu.advance(std::numeric_limits<float>::min()).spawned == 2, "every-vertex birth count unchanged at zero detail");
        for (const auto& particle : cpu.particles())
            expect(particle.draw_eligible == !weather, "PS-35 every-vertex exemption is nonweather only");
    }
    // Retiring packed slot zero must not renumber surviving slot one.
    system.emitters = {drawable_emitter()}; system.emitters[0].spawn_interval = 1;
    system.emitters[0].stop_time = 0; system.emitters[0].lifetime = 1.5F;
    CpuSystem slots(system, 59, 3);
    // PS-10: cross each subsequent boundary to exercise slot retirement/reuse.
    static_cast<void>(slots.advance(std::numeric_limits<float>::min())); static_cast<void>(slots.advance(std::nextafter(1.0F,2.0F)));
    static_cast<void>(slots.advance(0.6F));
    expect(slots.particles().size() == 1 && slots.particles()[0].draw_slot == 1,
        "draw slot remains stable through packed storage compaction");
    static_cast<void>(slots.advance(0.4F));
    expect(slots.particles().size() == 2 && slots.particles()[1].draw_slot == 0,
        "retired slot is reused without replacing live particles");

    RecordingBackend backend;
    particles::EffectRegistry registry(backend);
    emitter.renderer_id = 38; emitter.blend_mode = 10;
    system.emitters = {emitter};
    expect(bool(registry.set_detail({1, 1, false})), "heat setting is independent of ordinary detail");
    const auto handle = registry.spawn(system, 60, 17);
    expect(bool(handle), "heat fixture spawns with heat disabled");
    if (handle) {
        const auto hidden_heat = registry.advance(handle.value(), std::numeric_limits<float>::min(), test_camera());
        expect(bool(hidden_heat) && hidden_heat.value().particles == 17 && hidden_heat.value().emitters[0].quads == 0,
            "disabled heat phase preserves particle aging and births");
        expect(bool(registry.set_detail({1, 1, true})), "heat can be enabled without changing LOD");
        const auto visible_heat = registry.advance(handle.value(), 0, test_camera());
        expect(bool(visible_heat) && visible_heat.value().emitters[0].quads == 17,
            "retained live heat particles appear when heat is reenabled");
        expect(!registry.set_detail({0, std::numeric_limits<float>::quiet_NaN()}), "registry rejects invalid detail atomically");
    }
}

// PS-54 (#9051): 0x2e (XY plane), 0x41 (kite) and 0x3b (heat) are independent V1 flags. A moving
// kite stretches along its motion even with 0x2e; 0x2e flattens only ordinary quads and the kite's
// zero-motion fallback; heat picks the draw phase without dropping either geometry.
void test_v1_kite_wins_over_xy_plane() {
    LegacyEmitter both; both.name = "xy kite"; both.blend = 1; both.world = true; both.tail = true;
    both.tail_size = 15; both.parent_link_strength = 1;
    LegacyEmitter heat_kite = both; heat_kite.name = "heat kite"; heat_kite.world = false; heat_kite.heat = true;
    LegacyEmitter heat_xy; heat_xy.name = "heat xy"; heat_xy.blend = 1; heat_xy.heat = true; heat_xy.world = true;
    LegacyEmitter plain_kite = both; plain_kite.name = "kite"; plain_kite.world = false;
    const auto loaded = particles::load_alo(legacy_system({both, heat_kite, heat_xy, plain_kite}), "xy-kite.alo");
    expect(bool(loaded), "PS-54: both-flag fixture parses");
    if (!loaded) return;
    const auto& emitters = loaded.value().emitters;
    expect(emitters[0].renderer_id == 52 && emitters[0].world_oriented && emitters[0].kite_sprite,
           "PS-54: 0x41 wins the family over 0x2e and both flags are kept");
    expect(emitters[1].renderer_id == 38 && emitters[1].kite_sprite, "PS-54: heat keeps its renderer and the kite flag");
    const auto plans = particles::plan_system(loaded.value());
    expect(plans[0].drawable && plans[0].family == particles::RenderFamily::kites && plans[0].kite_geometry
               && plans[0].world_plane, "PS-54: the both-flag plan draws kites with an XY-plane fallback");
    expect(plans[1].drawable && plans[1].phase == particles::DrawPhase::heat && plans[1].kite_geometry
               && !plans[1].world_plane, "PS-54: a heat kite stays in the heat phase with kite geometry");
    expect(plans[2].drawable && plans[2].phase == particles::DrawPhase::heat && plans[2].world_plane
               && !plans[2].kite_geometry, "PS-54: a heat XY-plane emitter keeps flat quads");
    expect(!plans[3].world_plane, "PS-54: a kite without 0x2e falls back to camera-facing corners");

    // Camera looks along +Y: a camera-facing quad keeps Y fixed, a flat XY quad keeps Z fixed.
    particles::CameraFrame camera;
    camera.position = {0, -100, 3}; camera.right = {1, 0, 0}; camera.up = {0, 0, 1};
    particles::Particle particle;
    particle.position = {0, 0, 3}; particle.size = 1; particle.motion_velocity = {1000, 0, 0};
    particle.velocity = {1000, 0, 0};
    const auto build = [&](const particles::EmitterRenderPlan& plan, particles::Particle value) {
        particles::VertexStream stream;
        value.emitter_index = plan.emitter_index;
        particles::build_stream(plan, std::span{&value, 1}, camera, stream);
        return stream;
    };
    const auto flat = [&](const particles::VertexStream& stream) {
        bool result = stream.vertices.size() == 4;
        for (const auto& vertex : stream.vertices) result = result && close(vertex.position.z, 3);
        return result && !close(stream.bounds_min.y, stream.bounds_max.y);
    };
    auto moving = build(plans[0], particle);
    expect(moving.quads == 1 && close(moving.bounds_min.x, -16) && close(moving.bounds_max.x, 1),
           "PS-54: a moving both-flag kite stretches along its motion (MD-07/MD-09), not a flat blob");
    auto heat_moving = build(plans[1], particle);
    expect(heat_moving.quads == 1 && close(heat_moving.bounds_min.x, -16),
           "PS-54: a moving heat kite stretches too");
    particle.motion_velocity = {}; particle.velocity = {};
    expect(flat(build(plans[0], particle)), "PS-54: a stationary both-flag kite falls back to a flat XY quad");
    const auto facing = build(plans[3], particle);
    expect(facing.vertices.size() == 4 && close(facing.bounds_min.y, 0) && close(facing.bounds_max.y, 0),
           "PS-54: a stationary plain kite falls back to a camera-facing quad");
    expect(flat(build(plans[2], particle)), "PS-54: a heat XY-plane quad lies flat");
}

void test_parser_retains_renderer_fields() {
    const auto spec = [](std::string name, const std::uint32_t blend) {
        LegacyEmitter value; value.name = std::move(name); value.blend = blend; return value;
    };
    LegacyEmitter alpha = spec("alpha", 2); alpha.no_depth = true; alpha.normal = "p_synthetic_depth.tga";
    LegacyEmitter kite = spec("kite", 1); kite.tail = true; kite.tail_size = 7.5F;
    LegacyEmitter heat = spec("heat", 10); heat.heat = true; heat.world = true;
    LegacyEmitter parent = spec("parent", 1); parent.spawn_on_death = 3;
    LegacyEmitter child=spec("child",1);child.parent_link_strength=0.5F;
    const Bytes bytes = legacy_system({alpha, kite, heat, child, spec("wrapped", 30), parent});
    const auto loaded = particles::load_alo(bytes, "synthetic-render.alo");
    expect(bool(loaded), "render fixture parses");
    if (!loaded) return;
    const auto& emitters = loaded.value().emitters;
    expect(emitters.size() == 6, "six emitters parsed");
    expect(emitters[0].color_texture == "p_synthetic_glow.tga" && emitters[0].normal_texture == "p_synthetic_depth.tga", "colour and depth textures retained");
    expect(emitters[0].blend_mode == 2 && emitters[0].disable_depth_test && emitters[0].renderer_id == 22, "alpha billboard fields retained");
    expect(emitters[1].renderer_id == 52 && close(emitters[1].tail_size, 7.5F), "kite tail retained");
    expect(emitters[2].renderer_id == 38 && emitters[2].world_oriented && emitters[2].blend_mode == 10, "heat renderer fields retained");
    expect(emitters[4].blend_mode == 30, "out-of-table selector is kept verbatim, never wrapped");
    expect(emitters[3].parent_emitter == 5 && emitters[3].spawn_on_parent_death && emitters[3].cpu_ready, "parent death creator is CPU ready");
    expect(emitters[3].creator_id==40&&emitters[3].bursting&&
        close(emitters[3].inherited_velocity_scale,0.5F)&&!emitters[3].inherit_parent_velocity,
        "V1 death creator forces velocity inheritance off despite link strength");
    const auto plans = particles::plan_system(loaded.value());
    expect(plans[0].drawable && plans[0].blend == particles::Blend::alpha && !plans[0].depth_test && !plans[0].depth_write, "alpha selector follows PrimAlpha state and noDepthTest");
    expect(plans[1].drawable && plans[1].family == particles::RenderFamily::kites && plans[1].blend == particles::Blend::additive, "additive kite plan");
    expect(plans[2].drawable && plans[2].family == particles::RenderFamily::heat_saturation && plans[2].phase == particles::DrawPhase::heat, "heat plan draws in the heat phase");
    expect(plans[3].drawable, "parent death child receives a drawable plan");
    expect(!plans[4].drawable && plans[4].cause.find("outside") != std::string::npos, "out-of-table selector fails closed");
}

void test_death_burst_ignores_parent_velocity(){
    LegacyEmitter child;child.name="death-child";child.parent_link_strength=0.5F;
    LegacyEmitter parent;parent.name="moving-parent";parent.velocity_x=4.0F;parent.spawn_on_death=0;
    const auto loaded=particles::load_alo(legacy_system({child,parent}),"death-velocity.alo");
    expect(bool(loaded),"V1 death velocity fixture parses");
    if(!loaded)return;
    particles::CpuSystem cpu(loaded.value(),17,128);
    static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
    const auto death=cpu.advance(2.0F);
    const auto found=std::find_if(cpu.particles().begin(),cpu.particles().end(),
        [](const particles::Particle& particle){return particle.emitter_index==0;});
    expect(death.death_bursts>0&&found!=cpu.particles().end(),"V1 parent death emits child particles");
    if(found!=cpu.particles().end())
        expect(close(found->velocity.x,0.0F),"V1 death child ignores nonzero parent velocity with 0x28 and 0x43 set");
}

void test_legacy_moving_kite() {
    LegacyEmitter authored;
    authored.tail = true;
    authored.tail_size = 15;
    authored.parent_link_strength = 1;
    const auto loaded = particles::load_alo(legacy_system({authored}), "moving-kite.alo");
    expect(bool(loaded), "MD-07: authored moving kite parses");
    if (!loaded) return;
    const auto& emitter = loaded.value().emitters.front();
    expect(emitter.inherit_emitter_motion && emitter.legacy_kite_motion,
           "MD-07: legacy inheritance and kite path are applied");
    particles::CpuSystem cpu(loaded.value(), 17, 128);
    cpu.set_origin({100, 0, 0});
    static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
    cpu.set_origin({110, 0, 0});
    static_cast<void>(cpu.advance(0.1F));
    expect(!cpu.particles().empty() && close(cpu.particles().front().motion_velocity.x, 100),
           "MD-07: a root particle follows inherited emitter movement");
    if (cpu.particles().empty()) return;
    expect(close(cpu.particles().front().position.x, 110),
           "MD-07: inherited velocity moves a free particle without changing its intrinsic velocity");
    particles::VertexStream stream;
    auto camera = test_camera();
    camera.right = {1, 0, 0}; camera.up = {0, 1, 0};
    const auto plan = particles::plan_emitter(emitter, 0);
    particles::build_stream(plan, cpu.particles().first(1), camera, stream);
    expect(stream.quads == 1 && close(stream.bounds_min.x, 107.5F) && close(stream.bounds_max.x, 111),
           "MD-09: an inheriting kite at a tenth of the fixed reference speed stretches a tenth of its length");
    if (stream.vertices.size() != 4) return;
    const auto& across_first = stream.vertices[1];
    const auto& across_second = stream.vertices[2];
    const auto glow_uv = cpu.particles().front().texcoords;
    expect(close((across_first.position.x + across_second.position.x) * 0.5F, 110)
        && close((across_first.position.y + across_second.position.y) * 0.5F, 0)
        && close((across_first.u + across_second.u) * 0.5F, glow_uv.x + glow_uv.z * 0.5F)
        && close((across_first.v + across_second.v) * 0.5F, glow_uv.y + glow_uv.w * 0.5F),
        "MD-07: the glow UV center stays at the head anchor on the across diagonal");
    auto particle = cpu.particles().front();
    particle.motion_velocity = {50, 0, 0};
    stream.clear();
    particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
    expect(close(stream.bounds_min.x, 108.25F), "MD-09: a slower kite shortens its tail against the reference speed");
    // MD-09: the reference is fixed, so a particle born by a stationary emitter (hull hit) is not
    // stretched to the full authored length; only reaching the reference speed gives full length.
    particle.motion_velocity = {1000, 0, 0};
    stream.clear();
    particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
    expect(close(stream.bounds_min.x, 94), "MD-09: a kite at the reference speed has the authored-length streak");
    particle.motion_velocity = {2000, 0, 0};
    stream.clear();
    particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
    expect(close(stream.bounds_min.x, 94), "MD-09: a faster kite is capped at the authored length");
    particle.motion_velocity = {};
    stream.clear();
    particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
    expect(close(stream.bounds_min.x, 109) && close(stream.bounds_max.x, 111),
           "MD-07: zero movement draws an unstretched quad");
    particles::CpuSystem repeated(loaded.value(), 17, 128);
    repeated.set_origin({100, 0, 0}); static_cast<void>(repeated.advance(std::numeric_limits<float>::min()));
    repeated.set_origin({110, 0, 0}); static_cast<void>(repeated.advance(0.1F));
    particles::VertexStream repeat_stream;
    particles::build_stream(plan, repeated.particles().first(1), camera, repeat_stream);
    stream.clear(); particles::build_stream(plan, cpu.particles().first(1), camera, stream);
    expect(particles::stream_hash(stream) == particles::stream_hash(repeat_stream),
           "MD-07: repeated inherited motion produces identical streams");

    // MD-08: inspect generated vertices under perspective, including off-centre
    // flight whose global camera-plane projection reverses its visible direction.
    camera = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, true};
    particle.size = 2;
    for (const auto position : {particles::Vec3{0, 0, -100}, particles::Vec3{70, 40, -100},
                               particles::Vec3{-70, -40, -100}}) {
        for (const auto velocity : {particles::Vec3{100, 20, -200}, particles::Vec3{-100, -20, 200},
                                   particles::Vec3{0, 0, -200}, particles::Vec3{20, 100, 50}}) {
            particle.position = position;
            particle.motion_velocity = velocity;
            stream.clear();
            particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
            const bool radial = position.x == 0 && position.y == 0 && velocity.x == 0 && velocity.y == 0;
            expect(stream.quads == 1, "MD-08: motion and radial fallback both draw");
            expect(stream.axis_samples == (radial ? 0U : 1U)
                && stream.axis_max_sine_error < 0.00001 && stream.axis_reversed == 0,
                "MD-08: generated particle head/tail match perspective frame displacement");
        }
    }
}

// MD-10 (#12383): a kite that does not inherit motion measures its tail against birth speed + gravity + acceleration.
// Without gravity a falling spray always drew the full authored tail and added about twice the light.
void test_falling_kite_reference() {
    auto camera = test_camera();
    camera.right = {1, 0, 0}; camera.up = {0, 1, 0};
    // Length of the drawn kite along x in half-widths, less its head (1) and unstretched tail (1).
    const auto tail = [&](const float gravity, const float link, const float speed) {
        LegacyEmitter spray;
        spray.tail = true; spray.tail_size = 10; spray.velocity_x = 35; spray.gravity = gravity;
        spray.parent_link_strength = link;
        const auto loaded = particles::load_alo(legacy_system({spray}), "falling-kite.alo");
        expect(bool(loaded), "MD-10: a kite with gravity parses");
        if (!loaded) return -1.0F;
        const auto plan = particles::plan_emitter(loaded.value().emitters.front(), 0);
        particles::Particle particle;
        particle.size = 1; particle.motion_velocity = {speed, 0, 0};
        particles::VertexStream stream;
        particles::build_stream(plan, std::span{&particle, 1}, camera, stream);
        expect(stream.quads == 1, "MD-10: the kite is drawn for either sign of gravity");
        return stream.quads == 1 ? stream.bounds_max.x - stream.bounds_min.x - 2.0F : -1.0F;
    };
    expect(close(tail(0, 0, 35), 10), "MD-10: without gravity the birth speed already gives the full tail");
    expect(close(tail(105, 0, 35), 2.5F), "MD-10: gravity 105 on birth speed 35 leaves a quarter of the tail at birth");
    expect(close(tail(105, 0, 70), 5), "MD-10: the tail grows with the speed of the fall");
    expect(close(tail(105, 0, 140), 10) && close(tail(105, 0, 280), 10), "MD-10: the full tail is the limit");
    expect(close(tail(-15, 0, 10), 5), "MD-10: upward gravity lowers the reference");
    expect(close(tail(-208, 0, 10), 10), "MD-10: a reference below zero leaves the full tail");
    expect(close(tail(105, 1, 100), 1), "MD-09: a kite that inherits motion ignores gravity in its reference");
}

void test_parent_link_rejection(){
    LegacyEmitter first;first.name="first";first.spawn_during_life=1;
    LegacyEmitter second;second.name="second";second.spawn_on_death=0;
    const auto cycle=particles::load_alo(legacy_system({first,second}),"cycle.alo");
    expect(!cycle&&cycle.error().code==particles::diagnostic_codes::structure,
        "V1 parent cycle is rejected at parse time");
    first.spawn_during_life=1;second.spawn_on_death=1;
    const auto duplicate=particles::load_alo(legacy_system({first,second}),"duplicate.alo");
    expect(!duplicate&&duplicate.error().code==particles::diagnostic_codes::structure,
        "V1 self-cycle is rejected even when another parent names that child");
    first.mesh_mode=3;second.mesh_mode=3;second.spawn_on_death=0;
    const auto mesh_cycle=particles::load_alo(legacy_system({first,second}),"mesh-cycle.alo");
    expect(!mesh_cycle&&mesh_cycle.error().code==particles::diagnostic_codes::structure,
        "mesh root precedence retains parent cycle rejection");
}

// PS-49: a child number that no emitter carries leaves that link empty; the rest of the file loads and draws.
void test_unresolved_child_link(){
    using Definition=particles::EmitterDefinition;
    const auto emits=[](const particles::SystemDefinition& system,const std::size_t emitter){
        particles::CpuSystem cpu(system,17,128);
        static_cast<void>(cpu.advance(std::numeric_limits<float>::min()));
        static_cast<void>(cpu.advance(1.0F));
        return std::any_of(cpu.particles().begin(),cpu.particles().end(),
            [&](const particles::Particle& particle){return particle.emitter_index==emitter;});
    };
    LegacyEmitter a,b,c,d;
    a.spawn_on_death=2;b.spawn_during_life=2;c.spawn_on_death=3;
    const auto shared=particles::load_alo(legacy_system({a,b,c,d}),"shared.alo");
    expect(shared&&shared.value().emitters.size()==6,"both parents keep the child and its descendant");
    if(shared&&shared.value().emitters.size()==6){
        const auto& defs=shared.value().emitters;
        expect(defs[2].parent_emitter==0&&defs[2].creator_id==40&&defs[2].bursting&&
            defs[4].parent_emitter==1&&defs[4].creator_id==39&&!defs[4].bursting,
            "death conversion does not change the other parent's trail");
        expect(defs[3].parent_emitter==2&&defs[5].parent_emitter==4,"each child keeps its own death link");
    }
    a.spawn_during_life=2;
    const auto both=particles::load_alo(legacy_system({a,b,c}),"both.alo");
    expect(both&&both.value().emitters.size()==5&&both.value().emitters[2].creator_id==39&&
        both.value().emitters[3].creator_id==40&&both.value().emitters[3].parent_emitter==0,
        "one parent can use the same child for trail and death");
    c.spawn_on_death=1;
    expect(!particles::load_alo(legacy_system({a,b,c}),"loop.alo"),"a second link cannot hide a cycle");
    // One past the end is what an emitter deleted from the middle of a file leaves behind.
    for(const std::uint32_t missing:{2U,0x7fffffffU,0xfffffffeU})for(const bool death:{false,true}){
        LegacyEmitter first;first.name="first";(death?first.spawn_on_death:first.spawn_during_life)=missing;
        LegacyEmitter second;second.name="second";
        const auto loaded=particles::load_alo(legacy_system({first,second}),"unresolved.alo");
        expect(bool(loaded),"PS-49: a child number no emitter carries does not refuse the file");
        if(!loaded)continue;
        const auto& emitters=loaded.value().emitters;
        expect(emitters.size()==2,"PS-49: every emitter of the file is kept");
        for(std::size_t index=0;index<emitters.size();++index){
            expect(emitters[index].parent_emitter==Definition::no_parent&&emitters[index].creator_id==34,
                "PS-49: an unresolved link makes no emitter a child");
            expect(emits(loaded.value(),index),"PS-49: both emitters spawn on their own");
        }
    }
    LegacyEmitter parent;parent.name="parent";parent.spawn_during_life=1;parent.spawn_on_death=2;
    LegacyEmitter trail;trail.name="trail";
    const auto mixed=particles::load_alo(legacy_system({parent,trail}),"half-resolved.alo");
    expect(mixed&&mixed.value().emitters[1].parent_emitter==0&&mixed.value().emitters[1].creator_id==39
        &&!mixed.value().emitters[1].spawn_on_parent_death,
        "PS-49: an unresolved death link leaves the trail link of the same emitter in place");
}

void test_plan_policy() {
    auto emitter = drawable_emitter();
    auto plan = particles::plan_emitter(emitter, 0);
    expect(plan.drawable && plan.family == particles::RenderFamily::billboard && plan.blend == particles::Blend::additive, "additive billboard");
    expect(plan.program == "Engine/PrimAdditive.fx" && plan.technique == "t1" && !plan.depth_write && plan.phase == particles::DrawPhase::transparent, "additive selector and depth-write policy");
    expect(!plan.sort_particles, "converted V1 renderers do not sort particles");
    emitter.blend_mode = 0; plan = particles::plan_emitter(emitter, 0);
    expect(plan.drawable && plan.blend == particles::Blend::opaque && plan.depth_write && plan.phase == particles::DrawPhase::opaque, "opaque selector writes depth");
    emitter.blend_mode = 3; plan = particles::plan_emitter(emitter, 0);
    expect(plan.drawable && plan.blend == particles::Blend::modulate, "modulate selector");
    for (const auto& [selector, blend] : {std::pair{4U, particles::Blend::additive}, std::pair{5U, particles::Blend::alpha},
                                          std::pair{6U, particles::Blend::modulate}}) {
        emitter.blend_mode = selector; plan = particles::plan_emitter(emitter, 0);
        expect(plan.drawable && plan.blend == blend && !plan.depth_write && plan.phase == particles::DrawPhase::transparent
            && plan.blend_selector == selector && plan.program.find("DepthSprite") != std::string::npos,
            "depth sprite selectors draw with their ordinary sibling blend and keep the authored selector");
    }
    emitter.blend_mode = 11; emitter.normal_texture = "bump.tga"; plan = particles::plan_emitter(emitter, 0);
    expect(plan.drawable && plan.blend == particles::Blend::bump_alpha && plan.normal_texture == "bump.tga"
        && plan.phase == particles::DrawPhase::transparent && !plan.depth_write, "bump alpha selector keeps its normal map");
    emitter.normal_texture.clear();
    for (const std::uint32_t selector : {7U, 8U, 9U, 12U, 13U}) {
        emitter.blend_mode = selector; plan = particles::plan_emitter(emitter, 0);
        expect(!plan.drawable && !plan.cause.empty(), "unsupported selector fails closed with a cause");
    }
    emitter.blend_mode = 10; plan = particles::plan_emitter(emitter, 0);
    expect(!plan.drawable, "PrimHeat outside the heat renderer fails closed");
    for (const std::uint32_t selector : {1U, 2U}) {
        emitter.blend_mode = selector; emitter.renderer_id = 38; plan = particles::plan_emitter(emitter, 0);
        expect(plan.drawable && plan.blend == particles::Blend::heat_distortion && plan.phase == particles::DrawPhase::heat
            && plan.program == "Engine/PrimHeat.fx" && plan.blend_selector == selector,
            "corpus heat selectors draw as screen distortion and keep the authored selector");
    }
    emitter.blend_mode = 3; plan = particles::plan_emitter(emitter, 0);
    expect(!plan.drawable && plan.cause.find("selector 3") != std::string::npos,
        "heat renderer with another selector fails closed");
    emitter.renderer_id = 24; plan = particles::plan_emitter(emitter, 0);
    expect(!plan.drawable && plan.cause.find("Chain") != std::string::npos, "renderer family without an adapter is named");
    emitter.renderer_id = 22; emitter.color_texture.clear(); plan = particles::plan_emitter(emitter, 0);
    expect(!plan.drawable, "an emitter with no texture is not drawn with a placeholder");
    expect(particles::legacy_blend_selectors().size() == 14, "fourteen legacy selectors are tabulated");
}

void test_quad_geometry() {
    particles::Particle particle; particle.position = {1, 2, 3}; particle.size = 2; particle.rotation = 0;
    particle.texcoords = {0.25F, 0.5F, 0.25F, 0.25F}; particle.color = {1, 0.5F, 0.25F, 0.75F};
    const particles::Particle list[] = {particle};
    const auto camera = test_camera();
    particles::VertexStream stream;
    auto plan = particles::plan_emitter(drawable_emitter(), 0);
    particles::build_stream(plan, list, camera, stream);
    expect(stream.quads == 1 && stream.vertices.size() == 4 && stream.indices.size() == 6, "one quad per particle");
    expect(stream.indices[0] == 0 && stream.indices[1] == 1 && stream.indices[2] == 2 && stream.indices[3] == 2 && stream.indices[4] == 1 && stream.indices[5] == 3, "alo-viewer index order");
    const particles::Vec3 forward = particles::Vec3{camera.right.y * camera.up.z - camera.right.z * camera.up.y,
        camera.right.z * camera.up.x - camera.right.x * camera.up.z, camera.right.x * camera.up.y - camera.right.y * camera.up.x};
    bool facing = true;
    for (const auto& vertex : stream.vertices) facing = facing && close(dot(minus(vertex.position, particle.position), forward), 0.0F, 0.001F);
    expect(facing, "billboard lies in the camera plane");
    expect(close(dot(minus(stream.vertices[0].position, particle.position), camera.right), -2) && close(dot(minus(stream.vertices[0].position, particle.position), camera.up), 2), "first corner is (-s,+s)");
    expect(close(stream.vertices[1].v, 0.75F) && close(stream.vertices[2].u, 0.5F) && close(stream.vertices[0].u, 0.25F), "texture cell mapping");
    expect(close(stream.vertices[3].color.w, 0.75F), "vertex colour carries alpha");

    auto emitter = drawable_emitter(); emitter.renderer_id = 28; plan = particles::plan_emitter(emitter, 0);
    stream.clear(); particles::build_stream(plan, list, camera, stream);
    bool flat = true; for (const auto& vertex : stream.vertices) flat = flat && close(vertex.position.z, 3);
    expect(flat, "XY-aligned quad stays in the world XY plane");

    emitter.renderer_id = 52; emitter.tail_size = 6; plan = particles::plan_emitter(emitter, 0);
    particles::Particle moving = particle; moving.velocity = {0, 0, 5};
    const particles::Particle kites[] = {moving};
    stream.clear(); particles::build_stream(plan, kites, camera, stream);
    const float tail = dot(minus(stream.vertices[0].position, moving.position), {0, 0, 1});
    expect(stream.quads == 1 && tail < -3.0F, "kite tail trails the velocity");

    particles::Particle other = particle; other.emitter_index = 1;
    const particles::Particle mixed[] = {particle, other};
    stream.clear(); plan = particles::plan_emitter(drawable_emitter(), 1);
    particles::build_stream(plan, mixed, camera, stream);
    expect(stream.quads == 1, "a stream only carries its own emitter's particles");
}

void test_finite_rotation_boundary() {
    particles::Particle particle;
    particle.position = {0, 0, 0};
    particle.size = 1;
    particle.rotation = std::numeric_limits<float>::max();
    particle.color = {1, 1, 1, 1};
    particle.texcoords = {0, 0, 1, 1};
    particles::VertexStream stream;
    particles::build_stream(particles::plan_emitter(drawable_emitter(), 0),
                            std::span{&particle, 1}, test_camera(), stream);
    expect(stream.vertices.size() == 4 && stream.indices.size() == 6 && stream.quads == 1,
           "finite radian rotation does not overflow through a second conversion");
}

void test_billboard_radian_rotation() {
    particles::Particle particle;
    particle.size = 2;
    particle.color = {1, 1, 1, 1};
    particle.texcoords = {0, 0, 1, 1};
    particle.rotation = 3.14159265358979323846F / 2;
    particles::VertexStream stream;
    particles::CameraFrame camera;
    camera.right = {1, 0, 0};
    camera.up = {0, 1, 0};
    auto emitter = drawable_emitter();
    for (const auto renderer : {22U, 28U}) {
        emitter.renderer_id = renderer;
        stream.clear();
        particles::build_stream(particles::plan_emitter(emitter, 0),
                                std::span{&particle, 1}, camera, stream);
        expect(stream.vertices.size() == 4, "radian quarter-turn creates a full quad");
        if (stream.vertices.size() != 4) continue;
        const auto corner = stream.vertices.front().position;
        expect(std::abs(corner.x + 2) < 0.0001F && std::abs(corner.y + 2) < 0.0001F,
               "PS-29 quarter-turn radians rotate the textured corner once in billboard and XY streams");
    }
}

void test_stream_validation() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const float max = std::numeric_limits<float>::max();
    particles::Particle valid;
    valid.position = {0, 0, 0}; valid.size = 1; valid.rotation = 0;
    valid.color = {1, 1, 1, 1}; valid.texcoords = {0, 0, 1, 1};
    auto billboard = particles::plan_emitter(drawable_emitter(), 0);
    auto camera = test_camera();
    const auto skips = [&](const particles::EmitterRenderPlan& plan,
                           const particles::Particle& particle,
                           const particles::CameraFrame& frame) {
        particles::VertexStream stream;
        particles::build_stream(plan, std::span{&particle, 1}, frame, stream);
        return stream.vertices.empty() && stream.indices.empty() && stream.quads == 0 &&
               finite_stream(stream);
    };
    auto invalid = valid;
    invalid.rotation = nan;
    expect(skips(billboard, invalid, camera), "NaN rotation skips billboard");
    invalid.rotation = inf;
    expect(skips(billboard, invalid, camera), "infinite rotation skips billboard");
    invalid = valid; invalid.color.x = nan;
    expect(skips(billboard, invalid, camera), "NaN color skips billboard");
    invalid.color.x = inf;
    expect(skips(billboard, invalid, camera), "infinite color skips billboard");
    invalid = valid; invalid.texcoords.x = nan;
    expect(skips(billboard, invalid, camera), "NaN UV skips billboard");
    invalid.texcoords.x = inf;
    expect(skips(billboard, invalid, camera), "infinite UV skips billboard");
    invalid = valid; invalid.texcoords = {max, max, max, max};
    expect(skips(billboard, invalid, camera), "finite UV endpoint overflow skips billboard");
    invalid = valid; invalid.position.x = inf;
    expect(skips(billboard, invalid, camera), "infinite position skips billboard");
    invalid = valid; invalid.size = nan;
    expect(skips(billboard, invalid, camera), "NaN size skips billboard");
    invalid.size = max; invalid.position.x = max;
    expect(skips(billboard, invalid, camera), "finite position arithmetic overflow skips billboard");
    auto bad_camera = camera; bad_camera.right.x = nan;
    expect(skips(billboard, valid, bad_camera), "NaN consumed camera axis skips billboard");
    bad_camera = camera; bad_camera.up.z = inf;
    expect(skips(billboard, valid, bad_camera), "infinite consumed camera axis skips billboard");
    bad_camera = camera; bad_camera.right = {max, 0, 0};
    invalid = valid; invalid.size = 2;
    expect(skips(billboard, invalid, bad_camera), "finite camera-axis multiplication overflow skips billboard");

    auto xy_emitter = drawable_emitter(); xy_emitter.renderer_id = 28;
    const auto xy = particles::plan_emitter(xy_emitter, 0);
    bad_camera = camera; bad_camera.position.x = nan;
    bad_camera.right.x = nan; bad_camera.up.z = inf;
    invalid = valid; invalid.velocity.x = nan;
    particles::VertexStream stream;
    particles::build_stream(xy, std::span{&invalid, 1}, bad_camera, stream);
    expect(stream.quads == 1 && finite_stream(stream),
           "XY ignores camera and velocity fields it does not consume");
    stream.clear();
    particles::build_stream(billboard, std::span{&invalid, 1}, camera, stream);
    expect(stream.quads == 1 && finite_stream(stream),
           "billboard ignores particle velocity it does not consume");
    bad_camera = camera; bad_camera.position.x = nan;
    stream.clear();
    particles::build_stream(billboard, std::span{&valid, 1}, bad_camera, stream);
    expect(stream.quads == 1 && finite_stream(stream),
           "billboard ignores camera position it does not consume");

    auto heat_emitter = drawable_emitter(); heat_emitter.renderer_id = 38; heat_emitter.blend_mode = 10;
    const auto heat = particles::plan_emitter(heat_emitter, 0);
    expect(skips(heat, valid, particles::CameraFrame{camera.position, {nan, 0, 0}, camera.up}),
           "heat quad rejects consumed nonfinite camera axis");

    auto kite_emitter = drawable_emitter(); kite_emitter.renderer_id = 52;
    kite_emitter.tail_size = 2;
    auto kite = particles::plan_emitter(kite_emitter, 0);
    invalid = valid; invalid.velocity = {0, 0, 1}; invalid.velocity.x = nan;
    expect(skips(kite, invalid, camera), "kite rejects NaN velocity");
    invalid = valid; invalid.velocity.z = inf;
    expect(skips(kite, invalid, camera), "kite rejects infinite velocity");
    invalid = valid; invalid.velocity.z = max;
    expect(skips(kite, invalid, camera), "kite rejects finite velocity-length overflow");
    invalid = valid; invalid.velocity.z = 1;
    bad_camera = camera; bad_camera.position.x = inf;
    expect(skips(kite, invalid, bad_camera), "moving kite rejects consumed camera position");
    bad_camera = camera; bad_camera.right.x = nan; bad_camera.up.z = inf;
    stream.clear();
    invalid.rotation = nan;
    particles::build_stream(kite, std::span{&invalid, 1}, bad_camera, stream);
    expect(stream.quads == 1 && finite_stream(stream),
           "moving kite ignores rotation and unused camera axes");
    invalid = valid; invalid.rotation = nan;
    expect(skips(kite, invalid, bad_camera), "stationary kite rejects consumed fallback axes");
    invalid.rotation = 0;
    bad_camera = camera; bad_camera.position.x = nan;
    stream.clear();
    particles::build_stream(kite, std::span{&invalid, 1}, bad_camera, stream);
    expect(stream.quads == 1 && finite_stream(stream),
           "stationary kite ignores camera position");
    kite.tail_size = max;
    invalid.size = max;
    expect(skips(kite, invalid, camera), "finite kite tail overflow skips whole quad");

    auto second = valid; second.position.x = 10;
    invalid = valid; invalid.position.x = 1000; invalid.color.w = nan;
    const particles::Particle mixed[]{valid, invalid, second};
    stream.clear();
    particles::build_stream(xy, mixed, camera, stream);
    expect(stream.quads == 2 && stream.vertices.size() == 8 &&
           stream.indices == std::vector<std::uint32_t>({0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7}) &&
           close(stream.bounds_min.x, -1) && close(stream.bounds_max.x, 11) && finite_stream(stream),
           "valid-invalid-valid keeps complete quads, indices and valid-only bounds");
    const auto hash = particles::stream_hash(stream);
    const auto bounds_min = stream.bounds_min, bounds_max = stream.bounds_max;
    particles::build_stream(xy, std::span{&invalid, 1}, camera, stream);
    expect(stream.quads == 2 && stream.vertices.size() == 8 && stream.indices.size() == 12 &&
           particles::stream_hash(stream) == hash &&
           stream.bounds_min.x == bounds_min.x && stream.bounds_max.x == bounds_max.x,
           "invalid particle leaves an existing stream unchanged");
}

void test_fixed_seed_streams() {
    RecordingBackend first, second, other;
    const auto a = run(first, 1234, 90);
    const auto b = run(second, 1234, 90);
    const auto c = run(other, 4321, 90);
    expect(a == b, "identical per-frame effect hashes across two fixed-seed runs");
    expect(first.record == second.record, "identical emitted vertex streams across two fixed-seed runs");
    expect(first.vertices == second.vertices && first.vertices > 0, "same non-empty vertex volume");
    expect(a != c, "a different seed produces a different stream");
}

void test_release_and_replacement_lifecycle() {
    RecordingBackend backend;
    {
        particles::EffectRegistry registry(backend);
        const auto first = registry.spawn(mixed_system(), 77, 256);
        expect(bool(first), "first instance spawns");
        const auto* plans = registry.plans(first.value());
        const auto drawable = static_cast<std::size_t>(std::count_if(plans->begin(), plans->end(), [](const auto& plan) { return plan.drawable; }));
        expect(drawable == 3 && !(*plans)[3].drawable, "lit diffuse emitter is listed, three emitters drawn");
        expect(registry.live_backend_resources() == 3 && backend.live.size() == 3, "one backend resource per drawable emitter");
        std::vector<std::uint64_t> original;
        for (int frame = 0; frame < 20; ++frame) original.push_back(registry.advance(first.value(), 1.0F / 30.0F, test_camera()).value().hash);
        expect(bool(registry.release(first.value())), "release succeeds");
        expect(registry.live_backend_resources() == 0 && backend.live.empty() && registry.live_effects() == 0, "release frees every backend resource");
        const auto again = registry.release(first.value());
        expect(!again && again.error().code == particles::diagnostic_codes::unknown_effect, "double release is a diagnostic");
        expect(!registry.advance(first.value(), 0.1F, test_camera()), "a released handle cannot advance");

        const auto replacement = registry.spawn(mixed_system(), 77, 256);
        expect(bool(replacement) && replacement.value() != first.value(), "replacement gets a fresh handle");
        std::vector<std::uint64_t> replayed;
        for (int frame = 0; frame < 20; ++frame) replayed.push_back(registry.advance(replacement.value(), 1.0F / 30.0F, test_camera()).value().hash);
        expect(original == replayed, "replacement reproduces the released instance's streams");
        expect(registry.live_backend_resources() == 3, "replacement owns only its own resources");
        const auto kept = registry.spawn(mixed_system(), 5, 64);
        expect(bool(kept) && registry.live_effects() == 2, "second live instance");
    }
    expect(backend.live.empty() && backend.created == backend.destroyed, "registry destruction frees every remaining resource");
    expect(backend.invalid_updates == 0 && backend.invalid_destroys == 0, "no update or destroy reaches a freed resource");

    RecordingBackend refusing; refusing.refuse_emitter = 1;
    {
        particles::EffectRegistry registry(refusing);
        const auto handle = registry.spawn(mixed_system(), 3, 64);
        const auto& plan = (*registry.plans(handle.value()))[1];
        expect(!plan.drawable && !plan.cause.empty(), "backend refusal is reported per emitter");
        expect(registry.live_backend_resources() == 2 && !registry.diagnostics().empty(), "refused emitter owns nothing and leaves a diagnostic");
        const auto stats = registry.advance(handle.value(), 0.5F, test_camera());
        expect(stats && !stats.value().emitters[1].drawn && stats.value().emitters[1].quads == 0, "refused emitter is not drawn some other way");
    }
    expect(refusing.live.empty(), "refused-emitter instance leaks nothing");

    RecordingBackend peaks;
    {
        particles::EffectRegistry registry(peaks);
        const auto handle = registry.spawn(mixed_system(), 5, 256);
        const auto stats = registry.advance(handle.value(), 0.5F, test_camera());
        expect(bool(stats), "peak-alpha effect advances");
        for (const auto& [resource, stream] : peaks.last) {
            float peak = 0.0F;
            for (const auto& vertex : stream.vertices) peak = std::max(peak, vertex.color.w);
            const auto& emitter = stats.value().emitters[peaks.live.at(resource)];
            expect(stream.quads != 0 && peak > 0.0F && peak < 1.0F, "fading emitter uploads a partial alpha");
            expect(emitter.maximum_alpha == peak, "frame stats carry the uploaded stream's peak vertex alpha");
        }
        expect(stats.value().emitters[3].maximum_alpha == 0.0F, "an undrawn emitter reports no alpha");
    }
}

void test_corruption_registry_settings() {
    // A destruction born at logical frame 100 is first consumed while paused at 110.
    // Compare against an untouched same-seed effect, including continuation after resume.
    {
        RecordingBackend paused_backend, control_backend;
        particles::EffectRegistry paused_registry(paused_backend), control_registry(control_backend);
        const auto paused_handle = paused_registry.spawn(mixed_system(), 21, 256);
        const auto control_handle = control_registry.spawn(mixed_system(), 21, 256);
        expect(paused_handle && control_handle, "delayed paused destruction fixtures spawn");
        if (paused_handle && control_handle) {
            expect(bool(eawr::viewer::galactic::catch_up_corruption_effect(
                paused_registry, paused_handle.value(), 10.0 / 30.0, 0.0, test_camera())),
                "paused delayed publication succeeds without catch-up");
            for (int tick = 0; tick < 3; ++tick) {
                const auto paused_frame = paused_registry.advance(paused_handle.value(), 0.0F, test_camera());
                const auto control_frame = control_registry.advance(control_handle.value(), 0.0F, test_camera());
                expect(paused_frame && control_frame && paused_frame.value().particles == 0
                    && paused_frame.value().hash == control_frame.value().hash,
                    "a paused tick does not birth or advance delayed destruction particles");
            }
            const auto resumed_frame = paused_registry.advance(paused_handle.value(), 0.25F, test_camera());
            const auto control_frame = control_registry.advance(control_handle.value(), 0.25F, test_camera());
            expect(resumed_frame && control_frame && resumed_frame.value().particles > 0
                && resumed_frame.value().hash == control_frame.value().hash,
                "resume retains the untouched effect age and RNG state");
        }
    }
    RecordingBackend backend; particles::EffectRegistry registry(backend);
    const auto handle = registry.spawn(mixed_system(), 21, 256);
    expect(bool(handle), "corruption registry fixture spawns");
    if (!handle) return;
    expect(bool(registry.set_dynamic(handle.value(), 2, 0)), "registry forwards dynamic settings");
    const auto none = registry.advance(handle.value(), 0.1F, test_camera());
    expect(none && none.value().particles == 0, "registry zero energy creates no particles");
    expect(bool(registry.set_pinched_cylinder(handle.value(), 4, 80, 0.5F)), "registry forwards a live line volume");
    expect(bool(registry.set_dynamic(handle.value(), 2, 1)), "registry resumes ordinary energy");
    const auto resumed = registry.advance(handle.value(), 0.25F, test_camera());
    expect(resumed && resumed.value().particles > 0, "valid volume and energy draw after a change");
    expect(!registry.set_dynamic(handle.value(), -1, 1), "registry rejects invalid size");
    expect(bool(registry.release(handle.value())), "corruption effect releases");
    expect(!registry.set_dynamic(handle.value(), 1, 1) && !registry.set_pinched_cylinder(handle.value(), 1, 1, 1),
        "released effects reject dynamic mutation");
}

void test_effect_brightness() {
    RecordingBackend plain_backend;
    RecordingBackend bright_backend;
    particles::EffectRegistry plain(plain_backend);
    particles::EffectRegistry bright(bright_backend);
    const auto a = plain.spawn(mixed_system(), 21, 256);
    const auto b = bright.spawn(mixed_system(), 21, 256);
    expect(a && b, "brightness fixtures spawn");
    expect(bool(bright.set_brightness(b.value(), 1.0F)), "brightness 1 is accepted");
    const auto unit_a = plain.advance(a.value(), 0.25F, test_camera());
    const auto unit_b = bright.advance(b.value(), 0.25F, test_camera());
    expect(unit_a && unit_b && unit_a.value().hash == unit_b.value().hash, "brightness 1 leaves the streams unchanged");
    expect(bool(bright.set_brightness(b.value(), 0.2F)), "brightness 0.2 is accepted");
    const auto dim_a = plain.advance(a.value(), 1.0F / 30.0F, test_camera());
    const auto dim_b = bright.advance(b.value(), 1.0F / 30.0F, test_camera());
    expect(dim_a && dim_b && dim_a.value().particles == dim_b.value().particles, "brightness does not change the simulation");
    bool scaled = !plain_backend.last.empty() && plain_backend.last.size() == bright_backend.last.size();
    for (auto plain_stream = plain_backend.last.begin(), bright_stream = bright_backend.last.begin();
         scaled && plain_stream != plain_backend.last.end(); ++plain_stream, ++bright_stream) {
        const auto& p = plain_stream->second.vertices;
        const auto& q = bright_stream->second.vertices;
        scaled = p.size() == q.size();
        for (std::size_t index = 0; scaled && index < p.size(); ++index) {
            const auto byte_dim=[](const float value){return std::trunc(value*255*0.2F)/255;};
            scaled = close(q[index].color.x, byte_dim(p[index].color.x)) && close(q[index].color.y, byte_dim(p[index].color.y))
                && close(q[index].color.z, byte_dim(p[index].color.z)) && close(q[index].color.w, byte_dim(p[index].color.w))
                && q[index].position.x == p[index].position.x;
        }
    }
    expect(scaled, "every vertex's RGBA is multiplied by the brightness, geometry unchanged");
    const auto negative = bright.set_brightness(b.value(), -0.5F);
    expect(!negative && negative.error().code == particles::diagnostic_codes::invalid_value, "a negative brightness is a diagnostic");
    expect(!bright.set_brightness(b.value(), std::numeric_limits<float>::quiet_NaN()), "a non-finite brightness is a diagnostic");
    expect(bool(bright.release(b.value())), "brightness fixture releases");
    const auto released = bright.set_brightness(b.value(), 1.0F);
    expect(!released && released.error().code == particles::diagnostic_codes::unknown_effect, "a released handle takes no brightness");
}

// #433: an engine glow (an emitter-linked particle on a nozzle bone) drawn at 60 frames per
// second while its ship turns 90 degrees in half a second and moves: the emitters advance on
// every other frame (the 30 Hz clock) and are presented on the frames between. On every drawn
// frame the uploaded glow stands where it was born in the bone's frame, in the pose drawn that
// frame.
void test_emitter_glow_follows_turning_pose() {
    RecordingBackend backend;
    particles::EffectRegistry registry(backend);
    particles::SystemDefinition system;
    // Spawned off the emitter's origin, as an EnhancedMesh engine glow spawns across its nozzle mesh.
    auto glow = drawable_emitter(); glow.translater_id = 26; glow.position.point = {0.0F, 2.0F, 0.0F};
    system.emitters.push_back(glow);
    const auto handle = registry.spawn(system, 3, 16);
    expect(bool(handle), "glow fixture spawns");
    const particles::Vec3 bone{-3.0F, 1.0F, 0.0F};  // the nozzle in the ship's model space
    float worst = 0.0F;
    std::size_t presents = 0, measured = 0;
    for (int frame = 0; frame <= 30; ++frame) {
        const float seconds = static_cast<float>(frame) / 60.0F;
        const float yaw = 1.5707963F * std::min(1.0F, seconds / 0.5F);
        const float c = std::cos(yaw), s = std::sin(yaw);
        const particles::Basis3 basis{{c, s, 0.0F}, {-s, c, 0.0F}, {0.0F, 0.0F, 1.0F}};
        const particles::Vec3 origin{100.0F * seconds + c * bone.x - s * bone.y, s * bone.x + c * bone.y, 0.0F};
        expect(bool(registry.set_frame(handle.value(), {origin, basis})), "glow frame is set every drawn frame");
        const std::size_t uploads = backend.record.size();
        if (frame % 2 == 0) {
            const auto stats = registry.advance(handle.value(), 1.0F / 30.0F, test_camera());
            expect(bool(stats) && stats.value().particles == 1 && stats.value().has_bounds, "the glow is drawn on a sample");
        } else {
            expect(bool(registry.present(handle.value(), test_camera())), "the glow is presented between samples");
            ++presents;
        }
        expect(backend.record.size() == uploads + 1 && backend.last.size() == 1, "every frame uploads the glow's stream");
        if (backend.last.empty() || backend.last.begin()->second.quads != 1) continue;
        const auto& bounds = backend.last.begin()->second;
        const particles::Vec3 centre{(bounds.bounds_min.x + bounds.bounds_max.x) * 0.5F,
                                     (bounds.bounds_min.y + bounds.bounds_max.y) * 0.5F,
                                     (bounds.bounds_min.z + bounds.bounds_max.z) * 0.5F};
        const particles::Vec3 glow_at{origin.x - s * 2.0F, origin.y + c * 2.0F, origin.z};
        const particles::Vec3 off = minus(centre, glow_at);
        worst = std::max(worst, std::sqrt(dot(off, off)));
        ++measured;
    }
    expect(presents == 15, "half the frames are drawn between advances");
    expect(measured == 31, "the glow's quad is measured on every frame");
    expect(worst < 0.01F, "the glow stands on its bone in the drawn pose on every frame of the turn");
    expect(backend.created == 1, "the glow is one emitter for the whole turn, never spawned again");
    const auto released = registry.present(particles::EffectHandle{9999}, test_camera());
    expect(!released && released.error().code == particles::diagnostic_codes::unknown_effect,
           "presenting an unknown handle is a diagnostic");
}

// #439: a frame drawn between samples sets and presents every running effect. With 150 live
// effects (a third of the spawned handles already released, so live handles are not contiguous)
// that frame allocates nothing once the streams have grown, and uploads each effect once.
class CountingBackend final : public particles::RenderBackend {
public:
    std::uint64_t create_emitter(const particles::EmitterRenderPlan&) override { return ++next_; }
    void update_emitter(std::uint64_t, const particles::VertexStream& stream) override {
        ++updates; quads += stream.quads;
    }
    void destroy_emitter(std::uint64_t) override {}
    std::size_t updates{}, quads{};
private:
    std::uint64_t next_{};
};

void test_present_allocates_nothing() {
    CountingBackend backend;
    particles::EffectRegistry registry(backend);
    particles::SystemDefinition system;
    auto glow = drawable_emitter(); glow.translater_id = 26; glow.position.point = {0.0F, 2.0F, 0.0F};
    system.emitters.push_back(glow);
    std::vector<particles::EffectHandle> handles;
    for (std::uint32_t index = 0; index < 225; ++index) {
        const auto handle = registry.spawn(system, index + 1U, 16);
        expect(bool(handle), "present fixture spawns");
        if (!handle) return;
        if (index % 3 == 0) expect(bool(registry.release(handle.value())), "present fixture releases a third");
        else handles.push_back(handle.value());
    }
    expect(handles.size() == 150 && registry.live_effects() == 150, "150 effects run");
    const auto camera = test_camera();
    const particles::Basis3 identity{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}};
    const particles::Basis3 quarter{{0.0F, 1.0F, 0.0F}, {-1.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 1.0F}};
    for (const particles::EffectHandle handle : handles) {
        expect(bool(registry.set_frame(handle, {{0.0F, 0.0F, 0.0F}, identity})), "present fixture frame");
        expect(bool(registry.advance(handle, 1.0F / 30.0F, camera)), "present fixture samples");
        expect(bool(registry.present(handle, camera)), "present fixture presents");
    }
    const std::size_t updates = backend.updates, quads = backend.quads;
    bool presented = true;
    const std::size_t before = global_allocations.load(std::memory_order_relaxed);
    for (const particles::EffectHandle handle : handles) {
        presented = bool(registry.set_frame(handle, {{1.0F, 0.0F, 0.0F}, quarter})) && presented;
        presented = bool(registry.present(handle, camera)) && presented;
    }
    const std::size_t allocated = global_allocations.load(std::memory_order_relaxed) - before;
    expect(presented, "every running effect is presented");
    expect(allocated == 0, "a frame presenting 150 effects allocates nothing");
    expect(backend.updates - updates == 150 && backend.quads - quads == 150, "each effect is uploaded once with its glow");
}

namespace {
// Runs every task inline on the calling thread: the executor dispatch path (its lambda and
// slicing) without threads, so the allocation counter stays deterministic.
class InlineExecutor final : public particles::StepExecutor {
public:
    bool run(const std::size_t count, const std::function<void(std::size_t)>& task) const override {
        for (std::size_t index = 0; index < count; ++index) task(index);
        ++runs;
        return true;
    }
    mutable std::size_t runs{};
};
} // namespace

// #638: the batched frame (advance_all, present_all) allocates nothing either once its streams,
// its statistics and its batch have grown.
void test_batch_present_allocates_nothing() {
    CountingBackend backend;
    // Measures the build and upload of a present; a clean present does neither.
    particles::EffectRegistry::set_clean_present_default(false);
    particles::EffectRegistry registry(backend);
    particles::EffectRegistry::set_clean_present_default(true);
    particles::SystemDefinition system;
    auto glow = drawable_emitter(); glow.translater_id = 26; glow.position.point = {0.0F, 2.0F, 0.0F};
    for (std::size_t emitter = 0; emitter < 4; ++emitter) system.emitters.push_back(glow);
    std::vector<particles::EffectHandle> handles;
    for (std::uint32_t index = 0; index < 150; ++index) {
        const auto handle = registry.spawn(system, index + 1U, 64);
        expect(bool(handle), "batch present fixture spawns");
        if (!handle) return;
        handles.push_back(handle.value());
    }
    const auto camera = test_camera();
    std::vector<particles::EffectFrameStats> stats;
    expect(bool(registry.advance_all(handles, 1.0F / 30.0F, camera, stats)), "batch fixture samples");
    expect(bool(registry.advance_all(handles, 1.0F / 30.0F, camera, stats)), "batch fixture samples again");
    expect(bool(registry.present_all(handles, camera)), "batch fixture presents");
    const std::size_t updates = backend.updates;
    const std::size_t before = global_allocations.load(std::memory_order_relaxed);
    const bool presented = bool(registry.present_all(handles, camera));
    const std::size_t allocated = global_allocations.load(std::memory_order_relaxed) - before;
    expect(presented, "every running effect is presented in one batch");
    expect(allocated == 0, "a batched frame presenting 150 effects allocates nothing");
    expect(backend.updates - updates == 600, "the batch uploads all four emitters of each effect once");
    const std::size_t before_advance = global_allocations.load(std::memory_order_relaxed);
    const bool advanced = bool(registry.advance_all(handles, 1.0F / 30.0F, camera, stats));
    const std::size_t advance_allocations = global_allocations.load(std::memory_order_relaxed) - before_advance;
    expect(advanced && advance_allocations == 0,
        "a steady multi-emitter batch retains statistics, particle buckets and callback storage");

    // The same frames through an executor: the dispatch lambda must stay within std::function's
    // small buffer (no capture growth) and the slicing must not allocate.
    InlineExecutor executor;
    registry.set_executor(&executor);
    expect(bool(registry.advance_all(handles, 1.0F / 30.0F, camera, stats)), "threaded fixture samples");
    expect(bool(registry.present_all(handles, camera)), "threaded fixture presents");
    const std::size_t runs = executor.runs;
    const std::size_t before_threaded = global_allocations.load(std::memory_order_relaxed);
    const bool threaded_advanced = bool(registry.advance_all(handles, 1.0F / 30.0F, camera, stats));
    const std::size_t threaded_advance_allocations = global_allocations.load(std::memory_order_relaxed) - before_threaded;
    const std::size_t before_threaded_present = global_allocations.load(std::memory_order_relaxed);
    const bool threaded_presented = bool(registry.present_all(handles, camera));
    const std::size_t threaded_present_allocations =
        global_allocations.load(std::memory_order_relaxed) - before_threaded_present;
    registry.set_executor(nullptr);
    expect(executor.runs > runs, "the threaded fixture dispatches through the executor");
    expect(threaded_advanced && threaded_advance_allocations == 0, "a steady batch advance through an executor allocates nothing");
    expect(threaded_presented && threaded_present_allocations == 0, "a batch present through an executor allocates nothing");
}

void test_camera_and_attachment_frames() {
    const auto camera = particles::camera_frame_from_render({0, 0, 10}, {0, 0, 0}, {0, 1, 0});
    // Render eye (0,0,10) is ALO (0,-10,0); render up +Y is ALO +Z.
    expect(close(camera.position.y, -10) && close(camera.up.z, 1) && close(camera.right.x, 1), "render camera converts to the ALO basis");

    playback::Matrix asset = playback::Player::identity_matrix();
    asset[0] = 0; asset[1] = 1; asset[4] = -1; asset[5] = 0; // 90 degrees about ALO Z
    asset[12] = 3; asset[13] = 4; asset[14] = 5;
    const auto frame = particles::emitter_frame_from_render(playback::Player::asset_to_render_transform(asset));
    expect(close(frame.origin.x, 3) && close(frame.origin.y, 4) && close(frame.origin.z, 5), "attachment origin round-trips to the ALO basis");
    expect(close(frame.basis.x.y, 1) && close(frame.basis.y.x, -1) && close(frame.basis.z.z, 1), "attachment basis round-trips to the ALO basis");

    // A bone that travels +10 X over one second, sampled on the fixed clock.
    eawr::assets::Model model;
    eawr::assets::Bone root; root.name = "root"; root.parent = -1;
    root.relative_transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    eawr::assets::Bone socket = root; socket.name = "socket"; socket.parent = 0; socket.relative_transform[11] = 2.0F;
    // UA-14: the clip drives every bone but the first, so the moving root sits under an untracked base.
    eawr::assets::Bone base = root; base.name = "base";
    root.parent = 0;
    socket.parent = 1;
    model.bones = {base, root, socket};
    eawr::assets::Animation animation;
    animation.stored_frame_count = 2; animation.playable_frame_count = 1;
    animation.frames_per_second = 1.0F; animation.duration_seconds = 1.0F;
    eawr::assets::AnimationTrack track; track.bone_index = 0; track.bone_name = "root";
    track.samples = {{{0, 0, 0}, {1, 1, 1}, {0, 0, 0, 1}, true}, {{10, 0, 0}, {1, 1, 1}, {0, 0, 0, 1}, true}};
    animation.tracks.push_back(track);
    track.bone_index = 2; track.bone_name = "socket"; // holds its bind pose
    track.samples = {{{0, 0, 2}, {1, 1, 1}, {0, 0, 0, 1}, true}, {{0, 0, 2}, {1, 1, 1}, {0, 0, 0, 1}, true}};
    animation.tracks.push_back(track);
    const auto player = playback::Player::create(model, &animation);
    expect(bool(player), "synthetic attachment host binds");
    if (!player) return;

    RecordingBackend backend;
    particles::EffectRegistry registry(backend);
    particles::SystemDefinition system; auto emitter = drawable_emitter();
    emitter.spawn_interval = 0.1F; emitter.stop_time = 0.0F; emitter.lifetime = 0.05F;
    system.emitters.push_back(emitter);
    const auto handle = registry.spawn(system, 11, 64);
    constexpr float dt = 1.0F / 10.0F;
    bool followed = true;
    for (int step = 0; step < 8; ++step) {
        const float time = static_cast<float>(step) * dt;
        const auto pose = player.value().sample({time, playback::PlaybackMode::clamp, 0.0F});
        const auto attachment = player.value().attachment(pose.value(), "socket", playback::AttachmentSpace::model);
        expect(bool(attachment), "named attachment resolves");
        expect(bool(registry.set_frame(handle.value(), particles::emitter_frame_from_render(attachment.value().column_major))), "attachment frame applies");
        // PS-10/PS-42: admit a positive first update and cross later intervals strictly.
        const auto stats = registry.advance(handle.value(), step == 0 ? std::numeric_limits<float>::min() :
            dt + 0.0001F, test_camera());
        expect(bool(stats), "attached effect advances");
        // The newest particle was born at the socket on this frame's clock.
        const float expected_x = 10.0F * time;
        const auto live = stats.value().particles;
        followed = followed && live >= 1 && stats.value().has_bounds
            && stats.value().bounds_min.x <= expected_x + 1.01F && stats.value().bounds_max.x >= expected_x - 1.01F
            && close(stats.value().bounds_min.z + stats.value().bounds_max.z, 4.0F, 0.01F);
    }
    expect(followed, "effect follows the animated attachment under fixed time");
    const auto missing = player.value().attachment(player.value().sample({}).value(), "absent", playback::AttachmentSpace::model);
    expect(!missing, "a missing attachment is a diagnostic, not an origin fallback");
}

} // namespace particle_render_contracts
