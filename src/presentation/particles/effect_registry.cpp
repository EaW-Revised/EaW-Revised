#include "render_internal.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"
#include "eawr/presentation/particles/step_clock.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstring>
#include <thread>
#include <type_traits>
#include <limits>
#include <new>
#include <ostream>
#include <stdexcept>
#include <utility>

// Quad construction follows the MIT-licensed alo-viewer revision
// 9bb0053919cc5df8377610d4f91b11d956d6c2f4 (DirectX9/ParticleRenderers.cpp):
// corner order, the 0-1-2 / 2-1-3 index pattern, the texture-coordinate
// assignment. Legacy kite geometry follows MD-07. Blend, depth-write and phase policy
// are taken from the render state of the public Engine/Prim* effects that the
// legacy selector names; see docs/reports/P1-08-rendering.md.

namespace eawr::presentation::particles {
using namespace render_detail;
namespace {
using TimingClock = std::chrono::steady_clock;
std::atomic<bool> default_stream_bucketing{true};
std::atomic<bool> default_catchup_folding{true};
std::atomic<bool> default_clean_present{true};
std::atomic<std::size_t> default_slice_cap{StepExecutor::max_ordered};
std::atomic<bool> diagnostic_inert{false};
// Exact bit equality: a value that merely compares equal (-0 and +0) may still build another stream.
template<class T> bool same_bits(const T& left, const T& right) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    return std::memcmp(&left, &right, sizeof(T)) == 0;
}
bool same_camera(const CameraFrame& left, const CameraFrame& right) noexcept {
    return same_bits(left.position, right.position) && same_bits(left.right, right.right) &&
           same_bits(left.up, right.up) && left.collect_axis_diagnostics == right.collect_axis_diagnostics;
}
bool same_culling(const CullingFrame& left, const CullingFrame& right) noexcept {
    return left.valid == right.valid && left.enabled == right.enabled && same_bits(left.planes, right.planes);
}
bool same_emitter_frame(const EmitterFrame& left, const EmitterFrame& right) noexcept {
    return same_bits(left.origin, right.origin) && same_bits(left.basis, right.basis);
}
struct Measure final {
    explicit Measure(double* destination):destination_(destination),start_(destination?TimingClock::now():TimingClock::time_point{}){}
    ~Measure(){if(destination_)*destination_+=std::chrono::duration<double,std::milli>(TimingClock::now()-start_).count();}
    double* destination_;
    TimingClock::time_point start_;
};
}

struct EffectRegistry::LayoutTelemetry final {
    std::shared_ptr<const SystemDefinition> definition;
    std::vector<EmitterCapacity> capacities;
    std::vector<std::size_t> retired_dropped;
    std::size_t released{};
};

struct EffectRegistry::Instance final {
    Instance(EffectHandle id, SystemDefinition definition, const std::uint32_t seed,
             const std::size_t capacity, std::optional<MeshBinding> mesh_binding,
             const ParticleStorage storage = ParticleStorage::full)
        : handle(id), leave_particles(definition.leave_particles), plans(plan_system(definition)),
          cpu(std::move(definition), seed, capacity, std::move(mesh_binding), storage), streams(plans.size()),
          particle_buckets(plans.size()), grows(storage == ParticleStorage::needed) {
        bucket_particles = default_stream_bucketing.load(std::memory_order_relaxed) && std::count_if(plans.begin(), plans.end(), [](const auto& plan) {
            return plan.drawable;
        }) > 1;
        render_active.reserve(plans.size());
        for (std::size_t index = 0; index < plans.size(); ++index) {
            if (!plans[index].drawable) continue;
            const auto count = cpu.emitter_capacities()[index].stored;
            if (plans[index].sort_particles || plans[index].legacy_slot_order)
                streams[index].sorted_particles.reserve(count);
            if (bucket_particles) particle_buckets[index].reserve(count);
        }
    }

    void reserve_geometry(const std::size_t index, const bool rows) {
        const auto count = cpu.emitter_capacities()[index].stored;
        auto& stream = streams[index];
        if (rows) {
            stream.rows.reserve(count);
        } else {
            stream.vertices.reserve(count * (plans[index].triangles ? 3U : 4U));
            stream.indices.reserve(count * (plans[index].triangles ? 3U : 6U));
        }
    }

    // Every draw buffer a build can need, before it touches the last frame: the first ones, also for an emitter that has no
    // particle yet, and with ParticleStorage::needed room for everything alive. The particles can outgrow the first buffers;
    // these then grow in steps of half as much again, up to the reserve. False when there is no memory. A build after a true
    // result allocates nothing.
    [[nodiscard]] bool make_draw_room(const bool heat) noexcept {
        if (cpu.particles().empty()) return true;
        try {
            for (std::size_t index = 0; index < plans.size(); ++index) {
                auto& resource = resources[index];
                if (!resource.reserve_on_build || !plans[index].drawable || (!heat && plans[index].phase == DrawPhase::heat)) continue;
                reserve_geometry(index, resource.rows);
                resource.reserve_on_build = false;
            }
            if (!grows) return true;
            for (std::size_t index = 0; index < plans.size(); ++index) {
                const auto& plan = plans[index];
                const std::size_t alive = cpu.emitter_live(index), limit = cpu.emitter_capacities()[index].reserved;
                if (alive == 0 || !plan.drawable || (!heat && plan.phase == DrawPhase::heat)) continue;
                const auto room = [&](auto& values, const std::size_t each) {
                    if (alive * each > values.capacity())
                        values.reserve(std::max(alive * each, std::min(values.capacity() + values.capacity() / 2, limit * each)));
                };
                auto& stream = streams[index];
                if (plan.sort_particles || plan.legacy_slot_order) room(stream.sorted_particles, 1U);
                if (bucket_particles) room(particle_buckets[index], 1U);
                if (resources[index].rows) {
                    room(stream.rows, 1U);
                } else {
                    room(stream.vertices, plan.triangles ? 3U : 4U);
                    room(stream.indices, plan.triangles ? 3U : 6U);
                }
            }
        } catch (const std::bad_alloc&) {
            return false;
        } catch (const std::length_error&) {
            return false;
        }
        return true;
    }

    EffectHandle handle{};
    std::shared_ptr<const SystemDefinition> admitted_definition;
    std::size_t charged_bytes{};
    LayoutTelemetry* telemetry{};
    bool leave_particles{};
    std::vector<EmitterRenderPlan> plans;
    // A row-capable backend chooses the representation once at resource creation.
    // Keep that choice and the empty-span state with the id for each generation.
    struct Resource final {
        std::uint64_t id{};
        bool rows{};
        bool empty{};
        bool terminal{};
        bool reserve_on_build{};
    };
    std::vector<Resource> resources;
    CpuSystem cpu;
    // One stream per plan, kept between frames so a grown stream allocates nothing (#439); the
    // batched calls build them on the executor and upload them afterwards (#638).
    std::vector<VertexStream> streams;
    // Dense worker-produced render set; the caller commits it in authored plan order.
    std::vector<std::size_t> render_active;
    // Disjoint instance-local scratch: one scan replaces one full-system scan
    // per drawable emitter. Pointers keep particle bits and input order intact.
    std::vector<std::vector<const Particle*>> particle_buckets;
    bool grows{};      // ParticleStorage::needed
    bool kept_frame{}; // no memory for the last build: the streams are those of the last complete one, and the next present builds again
    bool bucket_particles{};
    std::uint64_t bucket_visits{}, stream_visits{};
    float brightness{1.0F};
    // Dirty tracking for present: the streams built last are exactly what a build now would
    // produce while nothing below changed (EffectRegistry::set_clean_present_default).
    bool dirty{true};
    bool frame_dirty{};
    Kept kept{Kept::no};
    bool frame_known{}, mesh_known{}, dynamic_known{};
    EmitterFrame frame_set{};

    // The instance's existing step/follow job owns its CPU state. Leave frame_dirty set until
    // publication so a moved frame still participates in clean-present and retry decisions.
    void apply_frame() {
        if (!frame_dirty) return;
        cpu.set_origin(frame_set.origin);
        cpu.set_basis(frame_set.basis);
    }

    // What an owner that only follows the effect's life reads of an update.
    void report_lifecycle(EffectFrameStats& output) const {
        output.particles = cpu.particles().size();
        output.elapsed_seconds = cpu.presentation_time();
        output.deferred_seconds = accumulated;
        output.detached = cpu.detached();
        output.finished = cpu.finished();
    }

    MeshFrame mesh_set{};
    float dynamic_size{}, dynamic_energy{};
    std::uint64_t built_environment{~std::uint64_t{0}};
    // What the last build saw, for a present where only the camera or the culling frame changed: the bounds of its
    // particles, the camera of its streams, what of that camera they use, and the backend's resubmit count.
    ParticleBounds bounds{};
    CameraFrame built_camera{};
    CameraUse camera_uses{};
    std::uint64_t built_resubmits{};
    bool visible{true};
    bool prepared{true};
    bool pending_upload{};
    // Only the most recent deferred sample can ever reach the backend. Its live
    // particles remain available up to the next advance, present or release.
    struct PendingGeometry { CameraFrame camera; float brightness; };
    std::optional<PendingGeometry> pending_geometry;
    bool stepped{};
    bool deferred{};
    std::size_t followed{};  // the linked particles the last put-off update carried along
    bool updated{};
    bool was_rendered{};
    bool hidden_before{};  // the last step was already one out of view
    bool backend_visible{true};
    bool exhausted{};
    float accumulated{};
    double step_ms{}, build_ms{};
    StreamBuildTimings stream_timing;
    double packing_ms{};
    bool measured_on_main{};
};

EffectRegistry::EffectRegistry(RenderBackend& backend)
    : backend_(&backend), clean_present_(default_clean_present.load(std::memory_order_relaxed)) {}

namespace {
// One slot per task: 0 not done, 2 done, 3 failed. The builders claim tasks in order, so the
// earliest finish first and the calling thread rarely has to wait.
struct OrderedRun final {
    const std::function<void(std::size_t)>* task;
    const std::function<void(std::size_t)>* consume;
    std::size_t count;
    std::thread::id caller;
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::array<std::atomic<std::uint8_t>, StepExecutor::max_ordered> state{};
    std::size_t consumed{};

    void build(const std::size_t index) {
        bool ok = false;
        try {
            (*task)(index);
            ok = true;
        } catch (...) {
        }
        if (!ok) failed.store(true, std::memory_order_relaxed);
        state[index].store(ok ? 2 : 3, std::memory_order_release);
        state[index].notify_all();
    }

    // The calling thread commits in order; when the next task is not done it builds one that
    // no thread has claimed, and waits only when every task is claimed.
    void commit() {
        while (consumed < count) {
            std::uint8_t seen = state[consumed].load(std::memory_order_acquire);
            while (seen < 2) {
                const std::size_t claim = next.fetch_add(1, std::memory_order_relaxed);
                if (claim < count) build(claim);
                else state[consumed].wait(seen, std::memory_order_acquire);
                seen = state[consumed].load(std::memory_order_acquire);
            }
            if (seen == 3) return;
            // A throwing commit fails the run and ends the commits (nothing is retried): the
            // executor's job wrapper would otherwise catch it and call commit() again.
            try {
                (*consume)(consumed);
            } catch (...) {
                failed.store(true, std::memory_order_relaxed);
                consumed = count;
                return;
            }
            ++consumed;
        }
    }

    // A builder that is not the caller: claims tasks until none is left; returns how many it built.
    std::size_t build_claims() {
        std::size_t built = 0;
        for (std::size_t claim = next.fetch_add(1, std::memory_order_relaxed); claim < count;
             claim = next.fetch_add(1, std::memory_order_relaxed)) {
            build(claim);
            ++built;
        }
        return built;
    }

    void work() {
        if (std::this_thread::get_id() == caller) {
            commit();
            return;
        }
        static_cast<void>(build_claims());
    }

    // HelpBoard::Entry::work: a thread outside the executor (PF lane-serial (a)).
    static std::size_t help(void* context) { return static_cast<OrderedRun*>(context)->build_claims(); }
};
} // namespace

bool StepExecutor::run_ordered(const std::size_t count, const std::function<void(std::size_t)>& task,
    const std::function<void(std::size_t)>& consume) const {
    if (count > max_ordered) return false;
    OrderedRun shared{.task = &task, .consume = &consume, .count = count, .caller = std::this_thread::get_id()};
    OrderedRun* const pointer = &shared;
    // Published for the run's whole length; retracted (no helper inside any more) before `shared` dies.
    HelpBoard* const board = help_board();
    const HelpBoard::Entry entry{.work = &OrderedRun::help, .context = pointer};
    struct Retract final {
        HelpBoard* board;
        ~Retract() { if (board != nullptr) board->retract(); }
    } retract{board};
    if (board != nullptr) board->publish(&entry);
    const bool ran = run(std::max<std::size_t>(participants(), 1), [pointer](const std::size_t) { pointer->work(); });
    // An executor that gave the caller no job leaves the commits to it, every task being done.
    if (ran && !shared.failed.load(std::memory_order_relaxed) && shared.consumed < shared.count) shared.commit();
    return ran && !shared.failed.load(std::memory_order_relaxed) && shared.consumed == shared.count;
}

void EffectRegistry::set_diagnostic_inert(const bool on) noexcept {
    diagnostic_inert.store(on, std::memory_order_relaxed);
}

void EffectRegistry::set_clean_present_default(const bool on) noexcept {
    default_clean_present.store(on, std::memory_order_relaxed);
}

void EffectRegistry::set_slice_cap_default(const std::size_t slices) noexcept {
    default_slice_cap.store(std::clamp<std::size_t>(slices, 1, StepExecutor::max_ordered), std::memory_order_relaxed);
}

void EffectRegistry::observe_environment(const CameraFrame& camera) {
    culling_ = backend_->culling_frame();
    // A backend that could not finish an upload asks for the same stream again.
    const std::uint64_t incomplete = backend_->incomplete_updates();
    const bool retry = incomplete != incomplete_updates_;
    incomplete_updates_ = incomplete;
    if (retry) ++resubmits_;
    if (!retry && environment_known_ && same_camera(camera, environment_camera_) && same_culling(culling_, environment_culling_)) return;
    environment_known_ = true;
    environment_camera_ = camera;
    environment_culling_ = culling_;
    ++environment_;
    backend_->observe_camera(camera);
}

EffectRegistry::FrameUploads::FrameUploads(EffectRegistry& registry, const bool enabled) noexcept
    : registry_(registry), enabled_(enabled) {
    if (enabled_) ++registry_.upload_scopes_;
}

EffectRegistry::FrameUploads::~FrameUploads() {
    if (!enabled_ || --registry_.upload_scopes_ != 0) return;
    // A destructor must not throw: an instance that cannot be packed or committed is rebuilt and
    // uploaded by its next present.
    try {
        static_cast<void>(registry_.commit_pending_uploads());
    } catch (...) {
        registry_.abandon_pending_uploads();
    }
}

core::Result<void> EffectRegistry::commit_pending_uploads() {
    batch_.clear();
    for (const auto& entry : instances_) {
        const auto& instance = entry.owner;
        if (!instance) continue;
        if (instance->pending_upload) batch_.push_back(instance.get());
    }
    auto outcome = [this]() -> core::Result<void> {
        if (batch_.empty()) return core::Result<void>::success();
        measurement_caller_ = measure_ ? std::this_thread::get_id() : std::thread::id{};
        return run_batch([this](const std::size_t index) {
            Instance& instance = *batch_[index];
            instance.measured_on_main = measure_ && std::this_thread::get_id() == measurement_caller_;
            pack_pending(instance);
        }, [this](const std::size_t index) { finish_pending(*batch_[index]); });
    }();
    // A failed or partial run leaves instances parked: pack and commit them here, in order.
    for (Instance* const instance : batch_) {
        if (!instance->pending_upload) continue;
        instance->measured_on_main = measure_;
        try {
            pack_pending(*instance);
        } catch (...) {
            instance->pending_upload = false;
            instance->pending_geometry.reset();
            instance->dirty = true;
            continue;
        }
        finish_pending(*instance);
    }
    batch_.clear();
    return outcome;
}

// This intermediate sample turned out to be the last one. Use the original
// camera and brightness. Detail and dynamic size setters call materialize_pending
// before they can change the particles used to build these streams.
void EffectRegistry::count_pending_geometry(Instance& instance) {
    instance.pending_geometry.reset();
    work_.streams_built += instance.plans.size();
    work_.particle_bucket_visits += instance.bucket_visits;
    work_.stream_particle_visits += instance.stream_visits;
}

void EffectRegistry::materialize_pending(Instance& instance) {
    if (const auto& pending = instance.pending_geometry) {
        build_streams(instance, pending->camera, pending->brightness, nullptr);
        count_pending_geometry(instance);
    }
}

void EffectRegistry::pack_pending(Instance& instance) const {
    instance.packing_ms = 0;
    if (const auto& pending = instance.pending_geometry) {
        // The outermost scope has closed. build_streams also packs at this point.
        // Leave the marker in place until the ordered commit, including on retry.
        build_streams(instance, pending->camera, pending->brightness, nullptr);
        return;
    }
    // build() returned early for an instance that was not prepared, and an exhausted instance's
    // streams were reset after its last build: neither has bytes to pack. (An eager pass packed the
    // exhausted stream before the reset; the commit's update(empty) takes the backend's empty path
    // either way, so the drawn result is the same.)
    if (!instance.prepared) return;
    for (const std::size_t index : instance.render_active) {
        const VertexStream& stream = instance.streams[index];
        if (instance.resources[index].id == 0U || !stream.has_geometry()) continue;
        Measure timer(measure_ ? &instance.packing_ms : nullptr);
        backend_->prepare_emitter(instance.resources[index].id, stream);
    }
}

void EffectRegistry::finish_pending(Instance& instance) noexcept {
    instance.pending_upload = false;
    if (instance.pending_geometry) count_pending_geometry(instance);
    if (measure_) {
        auto& stages = instance.measured_on_main ? timings_.main_stages_ms : timings_.worker_stages_ms;
        stages[4] += instance.packing_ms;
    }
    try {
        commit_upload(instance);
    } catch (...) {
        instance.dirty = true;
    }
}

void EffectRegistry::abandon_pending_uploads() noexcept {
    for (const auto& entry : instances_) {
        const auto& instance = entry.owner;
        if (!instance) continue;
        if (!instance->pending_upload) continue;
        instance->pending_upload = false;
        instance->pending_geometry.reset();
        instance->dirty = true;
    }
}

void EffectRegistry::set_catchup_folding_default(const bool on) noexcept {
    default_catchup_folding.store(on, std::memory_order_relaxed);
}

bool EffectRegistry::catchup_folding_default() noexcept {
    return default_catchup_folding.load(std::memory_order_relaxed);
}

void EffectRegistry::set_stream_bucketing_default(const bool on) noexcept {
    default_stream_bucketing.store(on, std::memory_order_relaxed);
}

EffectRegistry::~EffectRegistry() {
    static_cast<void>(finish_advance_all());
    while (!instances_.empty()) static_cast<void>(release(instances_.back().handle));
    evict_idle();
}

void EffectRegistry::evict_idle() noexcept {
    for (const auto& instance : idle_) {
        budget_->release(ResourceKind::cpu_effect, instance->charged_bytes);
        admission_.idle_bytes -= instance->charged_bytes;
        ++admission_.evicted;
    }
    idle_.clear();
}

void EffectRegistry::write_admission_report(std::ostream& output) const {
    output << "{\"eligible\":" << admission_.eligible << ",\"admitted\":" << admission_.admitted
        << ",\"refused\":" << admission_.refused << ",\"wanted_live_including_drains\":" << live_effects()
        << ",\"reused\":" << admission_.reused << ",\"evicted\":" << admission_.evicted
        << ",\"cpu_allocations\":" << admission_.allocations << ",\"cpu_live_payload_bytes\":" << admission_.live_bytes
        << ",\"cpu_idle_payload_bytes\":" << admission_.idle_bytes << ",\"cpu_high_water_payload_bytes\":" << admission_.high_water_bytes
        << ",\"requested_payload_bytes\":" << admission_.requested_bytes << ",\"refused_payload_bytes\":" << admission_.refused_bytes;
    const auto cpu = budget_->snapshot(ResourceKind::cpu_effect);
    const auto gpu = budget_->snapshot(ResourceKind::gpu_proxy);
    output << ",\"cpu_limit_bytes\":";
    if (cpu.limit_bytes) output << *cpu.limit_bytes; else output << "null";
    output << ",\"cpu_probe_available\":" << (cpu.probe_available ? "true" : "false")
        << ",\"gpu_probe_available\":" << (gpu.probe_available ? "true" : "false")
        << ",\"gpu_reserved_bytes\":";
    if (gpu.probe_available) output << gpu.reserved_bytes; else output << "null";
    output << ",\"refusal_reasons\":{\"budget_pressure\":" << admission_.refusals[1]
        << ",\"allocation_failed\":" << admission_.refusals[2] << ",\"definition_failure\":" << admission_.refusals[3]
        << ",\"arithmetic_failure\":" << admission_.refusals[4]
        << "},\"definition_preflight\":{\"missing_mesh\":" << admission_.missing_mesh
        << ",\"invalid_capacity\":" << admission_.invalid_capacity
        << ",\"no_drawable_plan\":" << admission_.no_drawable_plan
        << ",\"cached_refusals\":" << admission_.cached_refusals
        << "},\"allocation_failure_stages\":{\"cpu\":" << admission_.allocation_failure_stages[1]
        << ",\"backend\":" << admission_.allocation_failure_stages[2]
        << ",\"publication\":" << admission_.allocation_failure_stages[3] << "},\"emitters\":[";
    bool first = true;
    for (const auto& entry : instances_) {
        const auto& instance = entry.owner;
        if (!instance) continue;
        const auto capacities = instance->cpu.emitter_capacities();
        for (std::size_t index = 0; index < capacities.size(); ++index) {
            const auto& capacity = capacities[index];
            const auto live = std::count_if(instance->cpu.particles().begin(), instance->cpu.particles().end(),
                [&](const auto& particle) { return particle.emitter_index == index; });
            output << (first ? "" : ",") << "{\"handle\":" << instance->handle << ",\"emitter\":" << index
                << ",\"native_requested\":" << capacity.native_requested << ",\"scheduling_requested\":" << capacity.requested
                << ",\"reserved\":" << capacity.reserved << ",\"live\":" << live
                << ",\"dropped\":" << instance->cpu.emitter_dropped(index) << '}';
            first = false;
        }
    }
    output << "],\"layouts\":[";
    first = true;
    std::size_t layout_index{};
    for (const auto& layout : layout_telemetry_) {
        for (std::size_t index = 0; index < layout->capacities.size(); ++index) {
            const auto& capacity = layout->capacities[index];
            std::size_t live{}, dropped = layout->retired_dropped[index], owners{};
            for (const auto& entry : instances_) {
                const auto& instance = entry.owner;
                if (!instance || instance->telemetry != layout.get()) continue;
                ++owners;
                for (const auto& particle : instance->cpu.particles()) if (particle.emitter_index == index) ++live;
                const auto extra = instance->cpu.emitter_dropped(index);
                dropped += std::min(extra, std::numeric_limits<std::size_t>::max() - dropped);
            }
            output << (first ? "" : ",") << "{\"layout\":" << layout_index << ",\"emitter\":" << index << ",\"native_requested\":" << capacity.native_requested
                << ",\"scheduling_requested\":" << capacity.requested << ",\"reserved_per_instance\":" << capacity.reserved
                << ",\"live_instances\":" << owners << ",\"released_instances\":" << layout->released
                << ",\"live\":" << live << ",\"dropped\":" << dropped << '}';
            first = false;
        }
        ++layout_index;
    }
    output << "]}";
}

EffectRegistry::Admission EffectRegistry::spawn_authored(
    std::shared_ptr<const SystemDefinition> system, const std::uint32_t seed,
    std::optional<MeshBinding> mesh) {
    ++admission_.eligible;
    const auto fail_stage = std::exchange(fail_stage_, AdmissionStage::none);
    std::unique_ptr<Instance> instance;
    std::size_t charged{};
    std::size_t requested{};
    auto stage = AdmissionStage::cpu;
    const auto discard = [&] {
        if (instance) for (const auto& resource : instance->resources) if (resource.id != 0) {
            backend_->destroy_emitter(resource.id); --live_resources_;
        }
        budget_->release(ResourceKind::cpu_effect, charged);
        instance.reset(); charged = 0;
    };
    const auto reserve_payload = [&](const std::size_t bytes) {
        auto reservation = budget_->reserve(ResourceKind::cpu_effect, bytes);
        if (reservation == ReservationOutcome::budget_pressure) {
            const auto snapshot = budget_->snapshot(ResourceKind::cpu_effect);
            const auto fixed = snapshot.reserved_bytes - std::min(snapshot.reserved_bytes, admission_.idle_bytes);
            // Includes other budget consumers and any provisional charge for
            // this admission. Do not evict if reclaiming all our idle payload
            // still cannot make this request fit.
            if (snapshot.limit_bytes && (fixed > *snapshot.limit_bytes || bytes > *snapshot.limit_bytes - fixed))
                return reservation;
        }
        // Stable oldest-idle eviction; active and draining instances never move.
        while (reservation == ReservationOutcome::budget_pressure && !idle_.empty()) {
            const auto bytes_to_release = idle_.front()->charged_bytes;
            budget_->release(ResourceKind::cpu_effect, bytes_to_release); admission_.idle_bytes -= bytes_to_release;
            idle_.erase(idle_.begin()); ++admission_.evicted;
            reservation = budget_->reserve(ResourceKind::cpu_effect, bytes);
        }
        return reservation;
    };
    const auto refuse = [&](const Refusal reason, const char* message) {
        discard();
        ++admission_.refused; ++admission_.refusals[static_cast<std::size_t>(reason)];
        if (reason == Refusal::allocation_failed) ++admission_.allocation_failure_stages[static_cast<std::size_t>(stage)];
        // The counters retain every refusal; diagnostic text is sampled once
        // per reason so repeated pressure or invalid definitions stay bounded.
        if (admission_.refusals[static_cast<std::size_t>(reason)] == 1) {
            try {
                diagnostics_.push_back({std::string(diagnostic_codes::backend_resource), core::Severity::warning,
                    message, {}, {}, {}, {}});
            } catch (const std::bad_alloc&) { /* Typed refusal survives diagnostic allocation failure. */ }
        }
        admission_.refused_bytes += std::min(requested, std::numeric_limits<std::size_t>::max() - admission_.refused_bytes);
        admission_.requested_bytes += std::min(requested, std::numeric_limits<std::size_t>::max() - admission_.requested_bytes);
        return Admission{0, reason, false, requested, 0, stage};
    };
    try {
        if (!system) return refuse(Refusal::definition_failure, "effect definition is absent");
        const auto reject_definition = [&](const DefinitionFailure reason, const char* message) {
            if (reason == DefinitionFailure::missing_mesh) ++admission_.missing_mesh;
            else if (reason == DefinitionFailure::invalid_capacity) ++admission_.invalid_capacity;
            else ++admission_.no_drawable_plan;
            if (!message) ++admission_.cached_refusals;
            else if (!mesh) rejected_[next_rejected_++ % rejected_.size()] = {system, reason};
            // The original refusal already recorded the sampled diagnostic.
            return refuse(Refusal::definition_failure, message ? message : "effect definition previously refused");
        };
        if (next_handle_ == std::numeric_limits<EffectHandle>::max())
            return refuse(Refusal::arithmetic_failure, "effect handle generations exhausted");
        if (!mesh) {
            // Compare owners first to avoid acquiring every other definition.
            for (const auto& rejected : std::span(rejected_).first(std::min(next_rejected_, rejected_.size()))) {
                if (!rejected.definition.owner_before(system) && !system.owner_before(rejected.definition)
                    && rejected.definition.lock() == system)
                    return reject_definition(rejected.reason, nullptr);
            }
        }
        // A binding is inert without a mesh emitter; do not retain it in an
        // otherwise reusable CPU layout or let it prevent compatible reuse.
        if (std::none_of(system->emitters.begin(), system->emitters.end(),
            [](const auto& emitter) { return emitter.creator_id == 35; })) mesh.reset();
        // Publication cannot allocate once backend ownership has been acquired.
        if (instances_.size() == instances_.capacity())
            instances_.reserve(instances_.size() < instances_.max_size() / 2 ? (instances_.size() + 1) * 2 : instances_.max_size());
        const auto owners = idle_.size() + live_effects() + 1;
        if (idle_.capacity() < owners)
            idle_.reserve(owners < idle_.max_size() / 2 ? owners * 2 : idle_.max_size());
        const auto reusable = std::find_if(idle_.begin(), idle_.end(), [&](const auto& entry) {
            return !mesh && entry->admitted_definition == system;
        });
        const bool reused = reusable != idle_.end();
        if (reused) {
            instance = std::move(*reusable); idle_.erase(reusable);
            charged = instance->charged_bytes;
            requested = charged;
            admission_.idle_bytes -= charged;
            instance->cpu.reset(seed);
            instance->handle = next_handle_++;
            instance->brightness = 1; instance->visible = instance->prepared = instance->backend_visible = true;
            instance->pending_geometry.reset();
            instance->pending_upload = instance->stepped = instance->deferred = instance->updated = instance->was_rendered = instance->exhausted = false;
            instance->accumulated = 0; instance->render_active.clear();
            instance->dirty = true; instance->frame_dirty = false; instance->kept = Kept::no;
            instance->frame_known = instance->mesh_known = instance->dynamic_known = false;
            instance->built_environment = ~std::uint64_t{0};
            for (auto& stream : instance->streams) stream.clear();
            for (auto& bucket : instance->particle_buckets) bucket.clear();
        } else {
            std::size_t vertices{};
            if (mesh) {
                bool surface{};
                for (const auto& emitter : system->emitters)
                    surface |= emitter.creator_id == 35 && emitter.mesh_mode == MeshSpawnMode::random_surface;
                if (!validate_mesh_binding(*mesh, surface ? MeshSpawnMode::random_surface : MeshSpawnMode::random_vertex))
                    return refuse(Refusal::definition_failure, "effect mesh binding is invalid");
                for (const auto& submesh : mesh->geometry.submeshes) {
                    if (submesh.vertices.size() > std::numeric_limits<std::size_t>::max() - vertices)
                        return refuse(Refusal::arithmetic_failure, "effect vertex count overflows");
                    vertices += submesh.vertices.size();
                }
            }
            for (const auto& emitter : system->emitters) if (emitter.creator_id == 35 && !mesh)
                return reject_definition(DefinitionFailure::missing_mesh, "effect mesh emitter requires a binding");
            const auto capacity = authored_capacity(*system, vertices);
            if (!capacity) {
                const auto& message = capacity.error().message;
                if (message.find("overflow") != std::string::npos)
                    return refuse(Refusal::arithmetic_failure, message.c_str());
                return reject_definition(DefinitionFailure::invalid_capacity, message.c_str());
            }
            auto plans = plan_system(*system);
            // Render support is per emitter, independent of CPU validity. Keep
            // unsupported parents alive so their drawable children still emit.
            if (std::none_of(plans.begin(), plans.end(), [](const auto& plan) { return plan.drawable; }))
                return reject_definition(DefinitionFailure::no_drawable_plan, "effect has no supported render plan");
            const auto payload = CpuSystem::planned_memory_bytes(*system, capacity.value().emitters);
            if (!payload) return refuse(Refusal::arithmetic_failure, "effect CPU payload size overflows");
            std::size_t wanted = payload.value();
            const bool buckets = default_stream_bucketing.load(std::memory_order_relaxed)
                && std::count_if(plans.begin(), plans.end(), [](const auto& plan) { return plan.drawable; }) > 1;
            for (std::size_t index = 0; index < plans.size(); ++index) {
                const auto& plan = plans[index];
                if (!plan.drawable) continue;
                const auto width = (plan.triangles ? 3U : 4U) * sizeof(ParticleVertex)
                    + (plan.triangles ? 3U : 6U) * sizeof(std::uint32_t)
                    + ((plan.sort_particles || plan.legacy_slot_order) ? sizeof(const Particle*) : 0U)
                    + (buckets ? sizeof(const Particle*) : 0U);
                const auto count = capacity.value().emitters[index].reserved;
                if (count > (std::numeric_limits<std::size_t>::max() - wanted) / width)
                    return refuse(Refusal::arithmetic_failure, "effect stream payload size overflows");
                wanted += count * width;
            }
            requested = wanted;
            const auto reservation = reserve_payload(wanted);
            if (reservation != ReservationOutcome::reserved) return refuse(
                reservation == ReservationOutcome::budget_pressure ? Refusal::budget_pressure : Refusal::arithmetic_failure,
                "effect payload reservation refused");
            charged = wanted;
            if (fail_stage == AdmissionStage::cpu) throw std::bad_alloc{};
            instance = std::make_unique<Instance>(next_handle_++, *system, seed, capacity.value().total, std::move(mesh));
            // Budgeted instances can change backend format when reused. Keep their
            // original up-front quad reservation and payload accounting.
            for (std::size_t index = 0; index < instance->plans.size(); ++index)
                if (instance->plans[index].drawable) instance->reserve_geometry(index, false);
            ++admission_.allocations;
            std::size_t actual = instance->cpu.reserved_memory_bytes();
            std::size_t reserved{};
            for (const auto& entry : instance->cpu.emitter_capacities()) reserved += entry.reserved;
            if (reserved != capacity.value().total)
                return refuse(Refusal::definition_failure, "effect CPU layout does not support the authored reserves");
            for (const auto& stream : instance->streams) actual += stream.vertices.capacity() * sizeof(ParticleVertex)
                + stream.indices.capacity() * sizeof(std::uint32_t) + stream.sorted_particles.capacity() * sizeof(const Particle*);
            for (const auto& bucket : instance->particle_buckets) actual += bucket.capacity() * sizeof(const Particle*);
            if (actual < charged) budget_->release(ResourceKind::cpu_effect, charged - actual);
            else if (actual > charged) {
                const auto extra = reserve_payload(actual - charged);
                if (extra != ReservationOutcome::reserved) return refuse(
                    extra == ReservationOutcome::budget_pressure ? Refusal::budget_pressure : Refusal::arithmetic_failure,
                    "effect actual CPU payload reservation refused");
            }
            charged = actual;
            // Mesh frame state is binding-specific and never enters the reuse list.
            if (!instance->cpu.emitter_capacities().empty()) {
                for (const auto& emitter : system->emitters) if (emitter.creator_id == 35) { plans.clear(); break; }
                if (!plans.empty()) instance->admitted_definition = system;
            }
            instance->charged_bytes = charged;
            instance->resources.resize(instance->plans.size());
            const auto layout = std::find_if(layout_telemetry_.begin(), layout_telemetry_.end(), [&](const auto& entry) {
                return entry->definition == system && entry->capacities.size() == capacity.value().emitters.size()
                    && std::equal(entry->capacities.begin(), entry->capacities.end(), capacity.value().emitters.begin(),
                        [](const auto& a, const auto& b) { return a.native_requested == b.native_requested
                            && a.requested == b.requested && a.reserved == b.reserved; });
            });
            if (layout != layout_telemetry_.end()) instance->telemetry = layout->get();
            else {
                auto entry = std::make_unique<LayoutTelemetry>();
                entry->definition = system; entry->capacities = capacity.value().emitters;
                entry->retired_dropped.resize(entry->capacities.size());
                instance->telemetry = entry.get(); layout_telemetry_.push_back(std::move(entry));
            }
        }
        static_cast<void>(instance->cpu.set_detail(detail_));
        instance->cpu.set_ground(ground_);
        if (fail_stage == AdmissionStage::cpu) throw std::bad_alloc{};
        stage = AdmissionStage::backend;
        for (std::size_t index = 0; index < instance->plans.size(); ++index) {
            if (!instance->plans[index].drawable) continue;
            // The registry builds rows for an instanced resource (build()), so it may take one.
            const auto resource = backend_->create_row_emitter(instance->plans[index]);
            if (resource == 0) return refuse(Refusal::allocation_failed, "effect backend allocation failed");
            instance->resources[index] = {resource, backend_->instanced(resource)}; ++live_resources_;
        }
        if (fail_stage == AdmissionStage::backend) throw std::bad_alloc{};
        const auto handle = instance->handle;
        stage = AdmissionStage::publication;
        if (fail_stage == AdmissionStage::publication) throw std::bad_alloc{};
        instances_.push_back({handle, 0, std::move(instance)});
        index_slot(instances_.size() - 1);
        admission_.live_bytes += charged;
        admission_.high_water_bytes = std::max(admission_.high_water_bytes, admission_.live_bytes + admission_.idle_bytes);
        ++admission_.admitted; if (reused) ++admission_.reused;
        admission_.requested_bytes += std::min(requested, std::numeric_limits<std::size_t>::max() - admission_.requested_bytes);
        return {handle, Refusal::none, reused, requested, charged};
    } catch (const std::bad_alloc&) {
        return refuse(Refusal::allocation_failed, "effect allocation failed before atomic publication");
    } catch (const std::length_error&) {
        return refuse(Refusal::arithmetic_failure, "effect allocation length overflows");
    }
}

void EffectRegistry::index_slot(const std::size_t position) noexcept {
    if (position >= std::numeric_limits<std::uint32_t>::max()) return;
    auto& bucket = lookup_[instances_[position].handle % lookup_slots];
    bucket.newest = static_cast<std::uint32_t>(position);
    if (!bucket.oldest_plus_one) bucket.oldest_plus_one = bucket.newest + 1U;
}

// Keep handle validation in contiguous slots. A cache entry is only a hint: the tail
// can shrink, and an expired position can later hold a different generation.
std::size_t EffectRegistry::slot_index(const EffectHandle handle) const noexcept {
    const auto bucket = lookup_[handle % lookup_slots];
    std::size_t index = bucket.newest;
    if (bucket.oldest_plus_one && (index >= instances_.size() || instances_[index].handle != handle))
        index = bucket.oldest_plus_one - 1U;
    if (index >= instances_.size() || instances_[index].handle != handle) {
        const auto found = std::lower_bound(instances_.begin(), instances_.end(), handle,
            [](const LiveSlot& entry, const EffectHandle wanted) { return entry.handle < wanted; });
        if (found == instances_.end() || found->handle != handle) return instances_.size();
        index = static_cast<std::size_t>(found - instances_.begin());
    }
    return instances_[index].owner ? index : instances_.size();
}

EffectRegistry::Instance* EffectRegistry::find(const EffectHandle handle) const noexcept {
    const auto index = slot_index(handle);
    return index == instances_.size() ? nullptr : instances_[index].owner.get();
}

core::Diagnostic EffectRegistry::unknown(const EffectHandle handle) {
    core::Diagnostic diagnostic{std::string(diagnostic_codes::unknown_effect), core::Severity::error,
        "effect handle " + std::to_string(handle) + " is not live", {}, {}, {}, {}};
    diagnostics_.push_back(diagnostic);
    return diagnostic;
}

core::Result<EffectHandle> EffectRegistry::spawn(
    SystemDefinition system, const std::uint32_t seed, const std::size_t max_particles) {
    return spawn_impl(std::move(system),seed,max_particles,std::nullopt);
}

core::Result<EffectHandle> EffectRegistry::spawn(
    SystemDefinition system, const std::uint32_t seed, const std::size_t max_particles,
    MeshBinding mesh_binding) {
    return spawn_impl(std::move(system),seed,max_particles,std::move(mesh_binding));
}

core::Result<EffectHandle> EffectRegistry::spawn_impl(
    SystemDefinition system, const std::uint32_t seed, const std::size_t max_particles,
    std::optional<MeshBinding> mesh_binding) {
    const auto spawn_start=measure_?TimingClock::now():TimingClock::time_point{};
    const auto fail_mesh=[&](const std::string& message){
        core::Diagnostic diagnostic{std::string(diagnostic_codes::mesh_binding),
            core::Severity::error,message,{},{},{},{}};
        diagnostics_.push_back(diagnostic);
        return core::Result<EffectHandle>::failure(std::move(diagnostic));
    };
    bool needs_mesh{},needs_surface{};
    for(std::size_t index=0;index<system.emitters.size();++index){
        const auto& emitter=system.emitters[index];
        if(system.version!=AloParticleVersion::legacy_v1||!emitter.cpu_ready||
           emitter.creator_id!=35)continue;
        needs_mesh=true;
        if((emitter.mesh_mode!=MeshSpawnMode::random_vertex&&
            emitter.mesh_mode!=MeshSpawnMode::random_surface&&
            emitter.mesh_mode!=MeshSpawnMode::every_vertex)||
            !std::isfinite(emitter.mesh_surface_offset))
            return fail_mesh("EnhancedMesh emitter has invalid mode or surface offset");
        needs_surface|=emitter.mesh_mode==MeshSpawnMode::random_surface;
        std::size_t node=index;
        for(std::size_t hops=0;hops<=system.emitters.size();++hops){
            const auto parent=system.emitters[node].parent_emitter;
            if(parent==EmitterDefinition::no_parent)break;
            if(parent>=system.emitters.size()||hops==system.emitters.size())
                return fail_mesh("EnhancedMesh parent metadata contains an invalid or cyclic link");
            node=parent;
        }
    }
    if(needs_mesh&&!mesh_binding)return fail_mesh("EnhancedMesh emitter requires a mesh binding");
    if(mesh_binding){
        const auto checked=validate_mesh_binding(*mesh_binding,
            needs_surface?MeshSpawnMode::random_surface:MeshSpawnMode::random_vertex);
        if(!checked)return fail_mesh(checked.error().message);
        std::size_t vertices{};
        for(const auto& submesh:mesh_binding->geometry.submeshes)vertices+=submesh.vertices.size();
        for(const auto& emitter:system.emitters)if(system.version==AloParticleVersion::legacy_v1&&
            emitter.cpu_ready&&emitter.creator_id==35){
            const long double base=emitter.bursting?
                std::trunc(static_cast<long double>(emitter.particles_per_interval)):1.0L;
            const long double limit=std::ldexp(1.0L,std::numeric_limits<std::size_t>::digits);
            if(!std::isfinite(emitter.particles_per_interval)||base<0||
                base>=limit||
                (emitter.mesh_mode==MeshSpawnMode::every_vertex&&
                 base*vertices>=limit))
                return fail_mesh("EnhancedMesh spawn count overflows");
        }
    }
    if (next_handle_ == std::numeric_limits<EffectHandle>::max()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::backend_resource),
            core::Severity::error, "effect handle space is exhausted", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<EffectHandle>::failure(std::move(diagnostic));
    }
    auto instance = std::make_unique<Instance>(next_handle_++, std::move(system), seed,
        max_particles, std::move(mesh_binding), storage_);
    static_cast<void>(instance->cpu.set_detail(detail_));
    instance->cpu.set_ground(ground_);
    const auto backend_start=measure_?TimingClock::now():TimingClock::time_point{};
    if(measure_)timings_.spawn_cpu_ms+=std::chrono::duration<double,std::milli>(backend_start-spawn_start).count();
    Measure backend_time(measure_?&timings_.spawn_backend_ms:nullptr);
    instance->resources.resize(instance->plans.size());
    for (std::size_t index = 0; index < instance->plans.size(); ++index) {
        EmitterRenderPlan& plan = instance->plans[index];
        if (!plan.drawable) continue;
        // The registry builds rows for an instanced resource (build()), so it may take one.
        const std::uint64_t resource = backend_->create_row_emitter(plan);
        if (resource == 0U) {
            // The backend refused (for example a texture that did not resolve
            // or a shader the compiler rejected): the emitter is reported as
            // not drawn with that cause instead of being drawn another way.
            plan.drawable = false;
            plan.backend_resource_failure = backend_->failure_is_resource();
            const std::string detail = backend_->failure_cause();
            plan.cause = "backend could not create the emitter's resources"
                + (detail.empty() ? std::string{} : ": " + detail);
            diagnostics_.push_back({std::string(diagnostic_codes::backend_resource),
                core::Severity::warning, "emitter " + std::to_string(index) + ": " + plan.cause,
                {}, {}, {}, {}});
            continue;
        }
        instance->resources[index] = {resource, backend_->instanced(resource)};
        // These instances own a single generation. Reserve only the representation
        // the backend actually accepted, on the worker that first builds it.
        instance->resources[index].reserve_on_build = true;
        ++live_resources_;
    }
    const EffectHandle handle = instance->handle;
    instances_.push_back({handle, 0, std::move(instance)});
    index_slot(instances_.size() - 1);
    return core::Result<EffectHandle>::success(handle);
}

core::Result<void> EffectRegistry::set_frame(const EffectHandle handle, const EmitterFrame& frame) {
    Instance* const instance = find(handle);
    if (instance == nullptr) return core::Result<void>::failure(unknown(handle));
    if(!finite(frame.origin)||!finite(frame.basis.x)||!finite(frame.basis.y)||
       !finite(frame.basis.z)){
        core::Diagnostic diagnostic{std::string(diagnostic_codes::invalid_value),
            core::Severity::error,"emitter frame contains a non-finite value",{},{},{},{}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    if (!instance->frame_known || !same_emitter_frame(instance->frame_set, frame)) {
        instance->frame_set = frame;
        instance->frame_dirty = true;
        // The first origin establishes the velocity baseline even if several placements precede
        // the first step. Later writes change only the endpoint used by the next step or follow.
        if (!instance->frame_known) {
            instance->frame_known = true;
            instance->apply_frame();
        }
    }
    return core::Result<void>::success();
}

core::Result<void> EffectRegistry::set_mesh_frame(const EffectHandle handle, const MeshFrame& frame) {
    Instance* const instance = find(handle);
    if (instance == nullptr) return core::Result<void>::failure(unknown(handle));
    if (!instance->mesh_known || !same_bits(instance->mesh_set, frame)) {
        instance->mesh_known = true;
        instance->mesh_set = frame;
        instance->dirty = true;
    }
    auto result=instance->cpu.set_mesh_frame(frame);
    if(!result)diagnostics_.push_back(result.error());
    return result;
}

core::Result<void> EffectRegistry::set_detail(ParticleDetail detail) {
    if (!std::isfinite(detail.global) || !std::isfinite(detail.local)) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::invalid_value), core::Severity::error,
            "particle detail inputs must be finite", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    detail.global = std::clamp(detail.global, 0.0F, 1.0F);
    detail.local = std::clamp(detail.local, 0.0F, 1.0F);
    if (detail == detail_) return core::Result<void>::success();
    // Complete any pending builds before changing a single instance's draw eligibility.
    if (upload_scopes_ != 0) {
        for (const auto& entry : instances_) if (entry.owner) materialize_pending(*entry.owner);
    }
    for (const auto& entry : instances_) {
        const auto& instance = entry.owner;
        if (!instance) continue;
        instance->dirty = true;
        static_cast<void>(instance->cpu.set_detail(detail));
    }
    detail_ = detail;
    return core::Result<void>::success();
}

void EffectRegistry::set_ground(std::shared_ptr<const GroundTrace> ground) {
    ground_ = std::move(ground);
    for (const auto& entry : instances_) if (entry.owner) entry.owner->cpu.set_ground(ground_);
}

core::Result<void> EffectRegistry::set_brightness(const EffectHandle handle, const float brightness) {
    Instance* const instance = find(handle);
    if (instance == nullptr) return core::Result<void>::failure(unknown(handle));
    if (!std::isfinite(brightness) || brightness < 0.0F) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::invalid_value), core::Severity::error,
            "effect brightness must be finite and not negative", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    if (!same_bits(instance->brightness, brightness)) instance->dirty = true;
    instance->brightness = brightness;
    return core::Result<void>::success();
}

core::Result<void> EffectRegistry::set_dynamic(const EffectHandle handle, const float size, const float energy) {
    Instance* const instance = find(handle);
    if (!instance) return core::Result<void>::failure(unknown(handle));
    if (!instance->dynamic_known || !same_bits(instance->dynamic_size, size) || !same_bits(instance->dynamic_energy, energy)) {
        materialize_pending(*instance);
        instance->dynamic_known = true;
        instance->dynamic_size = size;
        instance->dynamic_energy = energy;
        instance->dirty = true;
    }
    return instance->cpu.set_dynamic(size, energy);
}

core::Result<void> EffectRegistry::set_pinched_cylinder(const EffectHandle handle,
    const float radius, const float height, const float fraction) {
    Instance* const instance = find(handle);
    if (!instance) return core::Result<void>::failure(unknown(handle));
    // This changes the definition's shape; its original immutable reuse key is
    // no longer compatible. Ordinary dynamic/frame controls are reset on reuse.
    instance->admitted_definition.reset();
    instance->dirty = true;
    return instance->cpu.set_pinched_cylinder(radius, height, fraction);
}

core::Result<EffectFrameStats> EffectRegistry::advance(
    const EffectHandle handle, const float delta_seconds, const CameraFrame& camera) {
    if (diagnostic_inert.load(std::memory_order_relaxed)) return core::Result<EffectFrameStats>::success(EffectFrameStats{});
    Instance* const instance = find(handle);
    if (instance == nullptr) return core::Result<EffectFrameStats>::failure(unknown(handle));
    EffectFrameStats stats;
    observe_environment(camera);
    instance->measured_on_main = true;
    instance->cpu.measure_phases(measure_);
    instance->step_ms = instance->build_ms = 0;
    { Measure timer(measure_?&instance->step_ms:nullptr); step(*instance, delta_seconds, stats); }
    { Measure timer(measure_?&instance->build_ms:nullptr); build(*instance, camera, &stats); }
    if (measure_) { timings_.scalar_step_ms += instance->step_ms; timings_.scalar_build_ms += instance->build_ms; }
    upload(*instance, true, stream_hashes_);
    return core::Result<EffectFrameStats>::success(std::move(stats));
}

core::Result<void> EffectRegistry::present(const EffectHandle handle, const CameraFrame& camera) {
    if (diagnostic_inert.load(std::memory_order_relaxed)) return core::Result<void>::success();
    Instance* const instance = find(handle);
    if (instance == nullptr) return core::Result<void>::failure(unknown(handle));
    observe_environment(camera);
    if (clean_present_ && is_clean(*instance)) {
        ++work_.presents_clean;
        return core::Result<void>::success();
    }
    instance->measured_on_main = true;
    instance->cpu.measure_phases(measure_);
    instance->step_ms = instance->build_ms = 0;
    auto kept = Kept::no;
    { Measure timer(measure_?&instance->build_ms:nullptr);
      kept = keep_present(*instance, camera);
      if (kept == Kept::no) build(*instance, camera, nullptr); }
    if (measure_) timings_.scalar_build_ms += instance->build_ms;
    if (kept != Kept::no) {
        finish_kept(*instance, kept);
        return core::Result<void>::success();
    }
    upload(*instance, false, false);
    return core::Result<void>::success();
}

core::Result<void> EffectRegistry::advance_all(const std::span<const EffectHandle> handles,
    const float delta_seconds, const CameraFrame& camera, std::vector<EffectFrameStats>& stats) {
    return advance_batch(handles, delta_seconds, {}, camera, stats);
}

core::Result<void> EffectRegistry::advance_all(const std::span<const EffectHandle> handles,
    const std::span<const float> delta_seconds, const CameraFrame& camera, std::vector<EffectFrameStats>& stats,
    const std::span<const std::uint8_t> intermediate, const std::span<const std::uint8_t> lifecycle_only) {
    if (!lifecycle_only.empty() && lifecycle_only.size() != handles.size()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the lifecycle mask needs one entry per effect", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    if (!intermediate.empty() && intermediate.size() != handles.size()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the intermediate mask needs one entry per effect", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    if (delta_seconds.size() != handles.size()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the particle batch needs one delta per effect", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    return advance_batch(handles, 0.0F, delta_seconds, camera, stats, intermediate, lifecycle_only);
}

core::Result<void> EffectRegistry::advance_batch(const std::span<const EffectHandle> handles,
    const float uniform_delta, const std::span<const float> deltas, const CameraFrame& camera,
    std::vector<EffectFrameStats>& stats, const std::span<const std::uint8_t> intermediate,
    const std::span<const std::uint8_t> lifecycle_only) {
    if (diagnostic_inert.load(std::memory_order_relaxed)) {
        stats.assign(handles.size(), EffectFrameStats{});
        return core::Result<void>::success();
    }
    if (auto resolved = resolve(handles); !resolved) return resolved;
    observe_environment(camera);
    stats.resize(batch_.size());
    measurement_caller_ = measure_ ? std::this_thread::get_id() : std::thread::id{};
    struct Inputs final {
        float uniform_delta;
        std::span<const float> deltas;
        const CameraFrame& camera;
        std::vector<EffectFrameStats>& stats;
        std::span<const std::uint8_t> intermediate;
        std::span<const std::uint8_t> lifecycle_only;
    };
    const Inputs inputs{uniform_delta, deltas, camera, stats,
        upload_scopes_ && !stream_hashes_ ? intermediate : std::span<const std::uint8_t>{},
        !stream_hashes_ ? lifecycle_only : std::span<const std::uint8_t>{}};
    auto ran = run_batch([this, &inputs](const std::size_t index) {
        advance_task(*batch_[index], inputs.deltas.empty() ? inputs.uniform_delta : inputs.deltas[index], inputs.camera,
            inputs.stats[index], measure_ && std::this_thread::get_id() == measurement_caller_,
            !inputs.intermediate.empty() && inputs.intermediate[index] != 0,
            !inputs.lifecycle_only.empty() && inputs.lifecycle_only[index] != 0);
    }, [this](const std::size_t index) {
        commit_step(*batch_[index]);
    });
    return ran;
}

void EffectRegistry::commit_step(Instance& instance) {
    if(measure_){timings_.batch_step_cpu_ms+=instance.step_ms;timings_.batch_build_cpu_ms+=instance.build_ms;}
    if (instance.kept != Kept::no) finish_kept(instance, std::exchange(instance.kept, Kept::no));
    else upload(instance, true, stream_hashes_);
}

void EffectRegistry::advance_task(Instance& instance, const float delta, const CameraFrame& camera,
    EffectFrameStats& slot, const bool on_caller, const bool intermediate, const bool lifecycle_only) const {
    // The slot keeps its per-emitter vector's storage; every field starts over.
    std::vector<EmitterFrameStats> emitters = std::move(slot.emitters);
    emitters.clear();
    slot = EffectFrameStats{};
    slot.emitters = std::move(emitters);
    instance.measured_on_main = on_caller;
    instance.cpu.measure_phases(measure_);
    instance.step_ms=instance.build_ms=0.0;
    { Measure timer(measure_?&instance.step_ms:nullptr); step(instance, delta, slot); }
    { Measure timer(measure_?&instance.build_ms:nullptr);
      // PS-38 puts most updates outside the view off. One that carried no linked particle along left everything the last
      // build saw as it was, so its streams stand as they do in a present where only the camera moved. One that did
      // still has nothing to draw while the grown outline stays outside the view.
      if (clean_present_ && lifecycle_only && !intermediate && upload_scopes_ == 0 && instance.deferred
          && (instance.followed == 0 || !instance.prepared) && keeps_streams(instance, camera)) {
          instance.kept = Kept::update;
          instance.report_lifecycle(slot);
      } else build(instance, camera, &slot, intermediate, lifecycle_only); }
}

core::Result<bool> EffectRegistry::begin_advance_all(const std::span<const EffectHandle> handles,
    const std::span<const float> delta_seconds, const CameraFrame& camera, std::vector<EffectFrameStats>& stats,
    const std::span<const std::uint8_t> lifecycle_only) {
    if (async_.active) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "an asynchronous particle batch is still running", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<bool>::failure(std::move(diagnostic));
    }
    if (delta_seconds.size() != handles.size()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the particle batch needs one delta per effect", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<bool>::failure(std::move(diagnostic));
    }
    if (!lifecycle_only.empty() && lifecycle_only.size() != handles.size()) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the lifecycle mask needs one entry per effect", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<bool>::failure(std::move(diagnostic));
    }
    if (diagnostic_inert.load(std::memory_order_relaxed)) return core::Result<bool>::success(false);
    // Inside a deferred-upload scope the pack waits for the scope's exit; a backend that does not allow
    // its commit beside the pack may not pack while the caller does other work either.
    if (executor_ == nullptr || handles.size() < 2 || upload_scopes_ != 0 || executor_->participants() < 2
        || !backend_->overlapped_commit_safe()) return core::Result<bool>::success(false);
    if (auto resolved = resolve(handles); !resolved) return core::Result<bool>::failure(resolved.error());
    observe_environment(camera);
    stats.resize(batch_.size());
    async_.batch.swap(batch_);
    batch_.clear();
    async_.deltas.assign(delta_seconds.begin(), delta_seconds.end());
    async_.lifecycle_only.clear();
    if (!stream_hashes_) async_.lifecycle_only.assign(lifecycle_only.begin(), lifecycle_only.end());
    async_.camera = camera;
    async_.stats = &stats;
    const std::size_t max_tasks = default_slice_cap.load(std::memory_order_relaxed);
    async_.tasks = std::min(async_.batch.size(), max_tasks);
    // The workers have no calling thread to measure: their stages count as worker stages.
    measurement_caller_ = std::thread::id{};
    async_.job = [this](const std::size_t slice) {
        const std::size_t count = async_.batch.size();
        const std::size_t first = count * slice / async_.tasks;
        const std::size_t last = count * (slice + 1) / async_.tasks;
        for (std::size_t index = first; index < last; ++index) {
            advance_task(*async_.batch[index], async_.deltas[index], async_.camera, (*async_.stats)[index], false, false,
                !async_.lifecycle_only.empty() && async_.lifecycle_only[index] != 0);
        }
    };
    if (!executor_->start_async(async_.tasks, async_.job)) {
        // Nothing started: hand the instances back so the caller's advance_all resolves them again.
        batch_.swap(async_.batch);
        batch_.clear();
        async_.job = nullptr;
        async_.stats = nullptr;
        return core::Result<bool>::success(false);
    }
    async_.active = true;
    return core::Result<bool>::success(true);
}

core::Result<void> EffectRegistry::finish_advance_all() {
    if (!async_.active) return core::Result<void>::success();
    async_.active = false;
    const bool ran = executor_->join_async();
    ++work_.batches;
    work_.tasks += async_.tasks;
    auto outcome = core::Result<void>::success();
    if (!ran) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the particle executor could not run a batch of " + std::to_string(async_.batch.size()) + " effects", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        outcome = core::Result<void>::failure(std::move(diagnostic));
    } else {
        // The commit, in handle order, on the calling thread: what the pipelined commit does one by one.
        for (Instance* const instance : async_.batch) commit_step(*instance);
    }
    async_.batch.clear();
    async_.job = nullptr;
    async_.stats = nullptr;
    return outcome;
}

core::Result<void> EffectRegistry::present_all(const std::span<const EffectHandle> handles, const CameraFrame& camera) {
    if (diagnostic_inert.load(std::memory_order_relaxed)) return core::Result<void>::success();
    if (auto resolved = resolve(handles); !resolved) return resolved;
    observe_environment(camera);
    if (clean_present_) {
        // A clean instance keeps the streams (and backend state) of its last build; only the
        // others are built and uploaded, in the order they were given.
        const auto kept = std::remove_if(batch_.begin(), batch_.end(), [this](const Instance* instance) {
            return is_clean(*instance);
        });
        work_.presents_clean += static_cast<std::uint64_t>(batch_.end() - kept);
        batch_.erase(kept, batch_.end());
    }
    measurement_caller_ = measure_ ? std::this_thread::get_id() : std::thread::id{};
    auto ran = run_batch([this, &camera](const std::size_t index) {
        Instance& instance = *batch_[index];
        instance.measured_on_main = measure_ && std::this_thread::get_id() == measurement_caller_;
        instance.cpu.measure_phases(measure_);
        instance.step_ms=instance.build_ms=0.0;
        Measure timer(measure_?&instance.build_ms:nullptr);
        instance.kept = keep_present(instance, camera);
        if (instance.kept == Kept::no) build(instance, camera, nullptr);
    }, [this](const std::size_t index) {
        Instance* const instance = batch_[index];
        if(measure_){timings_.batch_step_cpu_ms+=instance->step_ms;timings_.batch_build_cpu_ms+=instance->build_ms;}
        if (instance->kept != Kept::no) {
            finish_kept(*instance, std::exchange(instance->kept, Kept::no));
            return;
        }
        upload(*instance, false, false);
    });
    return ran;
}

core::Result<void> EffectRegistry::resolve(const std::span<const EffectHandle> handles) {
    batch_.clear();
    batch_.reserve(handles.size());
    EffectHandle repeated{};
    bool has_repeat = false;
    // A stamp makes a failed or completed batch obsolete without revisiting every
    // effect. Only the owner touches the slots, before the worker callbacks begin.
    if (++resolve_batch_ == 0) {
        for (auto& slot : instances_) slot.resolved_batch = 0;
        ++resolve_batch_;
    }
    for (const EffectHandle handle : handles) {
        const auto index = slot_index(handle);
        if (index == instances_.size()) {
            batch_.clear();
            return core::Result<void>::failure(unknown(handle));
        }
        auto& slot = instances_[index];
        if (slot.resolved_batch == resolve_batch_ && (!has_repeat || handle < repeated)) {
            repeated = handle;
            has_repeat = true;
        }
        slot.resolved_batch = resolve_batch_;
        batch_.push_back(slot.owner.get());
    }
    // Keep the smallest duplicate and let any unknown handle take precedence.
    if (has_repeat) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "effect handle " + std::to_string(repeated) + " appears twice in one batch", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        batch_.clear();
        return core::Result<void>::failure(std::move(diagnostic));
    }
    return core::Result<void>::success();
}

core::Result<void> EffectRegistry::run_batch(const std::function<void(std::size_t)>& task,
    const std::function<void(std::size_t)>& consume) {
    const std::size_t count = batch_.size();
    if (executor_ == nullptr || count < 2) {
        for (std::size_t index = 0; index < count; ++index) task(index);
        for (std::size_t index = 0; index < count; ++index) consume(index);
        return core::Result<void>::success();
    }
    // Contiguous slices of the batch in order, at most StepExecutor::max_ordered of them, which the pool's
    // workers claim; no two slices share an instance.
    const std::size_t max_tasks = default_slice_cap.load(std::memory_order_relaxed);
    const std::size_t tasks = std::min(count, max_tasks);
    batch_task_count_ = tasks;
    const auto start=measure_?TimingClock::now():TimingClock::time_point{};
    caller_work_ms_ = 0.0;
    const auto slice_range = [this](const std::size_t slice) {
        return std::pair<std::size_t, std::size_t>{batch_.size() * slice / batch_task_count_,
            batch_.size() * (slice + 1) / batch_task_count_};
    };
    // The commit overlaps the builds only when the executor has threads to build with and the
    // backend can take an update while it prepares other resources.
    const bool pipelined = executor_->participants() > 1 && backend_->overlapped_commit_safe();
    // The executor joins before returning, so it can refer to these stack callbacks.  Wrapping
    // them by reference avoids allocating a std::function for their three-pointer captures.
    const auto build_slice = [this, &task, &slice_range](const std::size_t slice) {
        Measure caller_timer(measure_&&std::this_thread::get_id()==measurement_caller_?&caller_work_ms_:nullptr);
        const auto [first, last] = slice_range(slice);
        for (std::size_t index = first; index < last; ++index) task(index);
    };
    bool ran = false;
    if (pipelined) {
        const auto consume_slice = [this, &consume, &slice_range](const std::size_t slice) {
            // The commits run on the caller: they are its work, not waiting for the pool.
            Measure caller_timer(measure_&&std::this_thread::get_id()==measurement_caller_?&caller_work_ms_:nullptr);
            const auto [first, last] = slice_range(slice);
            for (std::size_t index = first; index < last; ++index) consume(index);
        };
        ran = executor_->run_ordered(tasks, std::cref(build_slice), std::cref(consume_slice));
        if (ran) ++work_.pipelined_batches;
    } else {
        ran = executor_->run(tasks, std::cref(build_slice));
    }
    if(measure_){
        const double elapsed=std::chrono::duration<double,std::milli>(TimingClock::now()-start).count();
        timings_.executor_ms+=elapsed;
        // Includes dispatch/barrier overhead, not an exclusive OS wait counter.
        timings_.executor_wait_dispatch_ms+=std::max(0.0,elapsed-caller_work_ms_);
    }
    ++work_.batches;
    work_.tasks += tasks;
    if (!ran) {
        core::Diagnostic diagnostic{std::string(diagnostic_codes::batch), core::Severity::error,
            "the particle executor could not run a batch of " + std::to_string(count) + " effects", {}, {}, {}, {}};
        diagnostics_.push_back(diagnostic);
        return core::Result<void>::failure(std::move(diagnostic));
    }
    if (!pipelined) for (std::size_t index = 0; index < count; ++index) consume(index);
    return core::Result<void>::success();
}

void EffectRegistry::begin_measurement(const bool on) noexcept { measure_=on; timings_={}; }

void EffectRegistry::set_executor(const StepExecutor* const executor) noexcept { executor_ = executor; }
void EffectRegistry::set_stream_hashes(const bool on) noexcept { stream_hashes_ = on; }
void EffectRegistry::set_storage(const ParticleStorage storage) noexcept { storage_ = storage; }
void EffectRegistry::set_spread_hidden_steps(const bool on) noexcept { spread_hidden_steps_ = on; }
const RegistryWorkCounts& EffectRegistry::work() const noexcept { return work_; }

float EffectRegistry::hidden_step_seconds(const Instance& instance) const noexcept {
    // PS-38's limit, and with it the four samples of 0.03 s a hidden effect takes from one step to the next.
    constexpr float limit = 0.1F;
    if (!spread_hidden_steps_ || instance.hidden_before) return limit;
    // Halfway between samples, so the sum of the deltas may round either way.
    constexpr float sample = step_clock::seconds_per_frame;
    constexpr std::array<float, step_clock::hidden_frames> first{0.5F * sample, 1.5F * sample, 2.5F * sample, limit};
    return first[static_cast<std::size_t>(instance.handle % first.size())];
}

namespace {
// PS-26, WLEN-44: as the original's sphere query, a system that collects disturbances reads those whose sphere meets the
// sphere around its particles' box (centre, half diagonal; the emitter origin without particles), in scene order, up to the
// CPU input bound.
void select_wind_disturbances(CpuSystem& cpu, const Vec3 origin, const std::span<const WindDisturbance> scene) {
    if (!cpu.collects_wind_disturbances()) return;
    std::array<WindDisturbance, CpuSystem::max_wind_disturbances> chosen{};
    std::size_t count = 0;
    if (!scene.empty()) {
        Vec3 low = origin, high = origin;
        const auto live = cpu.particles();
        if (!live.empty()) low = high = live.front().position;
        for (const auto& particle : live) {
            low = {std::min(low.x, particle.position.x), std::min(low.y, particle.position.y), std::min(low.z, particle.position.z)};
            high = {std::max(high.x, particle.position.x), std::max(high.y, particle.position.y), std::max(high.z, particle.position.z)};
        }
        const Vec3 centre{(low.x + high.x) * 0.5F, (low.y + high.y) * 0.5F, (low.z + high.z) * 0.5F};
        const Vec3 extent{(high.x - low.x) * 0.5F, (high.y - low.y) * 0.5F, (high.z - low.z) * 0.5F};
        const float reach = std::sqrt(extent.x * extent.x + extent.y * extent.y + extent.z * extent.z);
        for (const auto& item : scene) {
            if (count == chosen.size()) break;
            const Vec3 offset{item.position.x - centre.x, item.position.y - centre.y, item.position.z - centre.z};
            if (std::sqrt(offset.x * offset.x + offset.y * offset.y + offset.z * offset.z) < reach + item.radius)
                chosen[count++] = item;
        }
    }
    static_cast<void>(cpu.set_wind_disturbances(std::span<const WindDisturbance>(chosen.data(), count)));
}
} // namespace

core::Result<void> EffectRegistry::set_wind_disturbances(const std::span<const WindDisturbance> disturbances) {
    for (const auto& item : disturbances) {
        const auto valid = [](const Vec3 value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); };
        if (!valid(item.position) || !valid(item.velocity) || !std::isfinite(item.radius) || item.radius <= 0
            || !std::isfinite(item.factor) || !std::isfinite(item.angular_limit))
            return core::Result<void>::failure({std::string(diagnostic_codes::invalid_value), core::Severity::error,
                "scene wind disturbances require finite values and positive radii", {}, {}, {}, {}});
    }
    wind_disturbances_.assign(disturbances.begin(), disturbances.end());
    return core::Result<void>::success();
}

void EffectRegistry::step(Instance& instance, const float delta_seconds, EffectFrameStats& stats) const {
    // Even a zero-delta build can clear frame_dirty. A paused present must still see the new
    // endpoint in the CPU system, and an offscreen group may follow instead of advancing.
    instance.apply_frame();
    instance.stepped = false;
    instance.deferred = false;
    select_wind_disturbances(instance.cpu, instance.frame_set.origin, wind_disturbances_);
    if (!culling_.enabled) {
        stats.advance = instance.cpu.advance(delta_seconds);
        instance.stepped = true;
        return;
    }
    if (!std::isfinite(delta_seconds) || delta_seconds <= 0.0F ||
        delta_seconds > std::numeric_limits<float>::max() - instance.accumulated ||
        instance.accumulated + delta_seconds > std::numeric_limits<float>::max() - instance.cpu.presentation_time()) return;
    instance.accumulated += delta_seconds;
    // PS-38: the first update establishes the transform; thereafter successful
    // submission admits the full saved time, otherwise equality at 0.1 s admits.
    // PS-42: zero delta cannot initialize or consume a generation.
    const bool hidden = instance.updated && !instance.was_rendered;
    if (hidden && instance.accumulated < hidden_step_seconds(instance)) {
        instance.deferred = delta_seconds > 0.0F;
        instance.followed = follow(instance);
        return;
    }
    instance.was_rendered = false;
    instance.hidden_before = hidden;
    if (instance.updated && (instance.accumulated == 0.0F || instance.cpu.finished())) return;
    stats.advance = instance.cpu.advance(instance.accumulated);
    instance.accumulated = 0.0F;
    instance.updated = true;
    instance.stepped = true;
}

void EffectRegistry::build(Instance& instance, const CameraFrame& camera, EffectFrameStats* const output,
                           const bool intermediate, const bool lifecycle_only) const {
    // All owners need lifecycle results. Only diagnostic consumers need a per-plan
    // vector and a second bounds reduction over the finished streams.
    auto* const stats = lifecycle_only ? nullptr : output;
    instance.pending_geometry.reset();
    instance.kept_frame = false;
    instance.bucket_visits = instance.stream_visits = 0;
    instance.stream_timing = {};
    instance.packing_ms = 0;
    const std::span<const Particle> live = instance.cpu.particles();
    instance.exhausted = instance.cpu.exhausted();
    const ParticleBounds bounds = instance.bounds = particle_bounds(instance.plans, live);
    instance.visible = intersects(bounds, culling_);
    instance.prepared = !culling_.enabled || (instance.visible && !instance.cpu.finished());
    if (output != nullptr) {
        instance.report_lifecycle(*output);
        // The next CPU step needs the render-admission bit, even on a frame
        // nobody draws. One guaranteed primitive proves it without sorting or
        // writing any vertices. Ambiguous cases retain the exact full builder.
        if (intermediate && instance.prepared && !instance.exhausted) {
            for (const Particle& particle : live) {
                const auto index = particle.emitter_index;
                if (index >= instance.plans.size()) continue;
                const auto& resource = instance.resources[index];
                const auto& plan = instance.plans[index];
                if (resource.id == 0 || (!detail_.heat && plan.phase == DrawPhase::heat)) continue;
                if (guarantees_geometry(plan, particle, camera, resource.rows)) {
                    instance.pending_geometry.emplace(Instance::PendingGeometry{camera, instance.brightness});
                    return;
                }
            }
        }
    }
    if (stats != nullptr) {
        stats->hash = stream_hashes_ && instance.prepared ? 0xcbf29ce484222325ULL : 0U;
        stats->emitters.resize(instance.plans.size());
        // The CPU already tracks all live slots per emitter, including particles masked from drawing.
        for (std::size_t index = 0; index < stats->emitters.size(); ++index)
            stats->emitters[index].particles = instance.cpu.emitter_live(index);
    }
    if (!instance.prepared) {
        // Finished/empty groups still retire their last submission. Camera or
        // fog rejection alone never proves that retained particles are empty.
        if (live.empty()) {
            instance.render_active.clear();
            for (auto& stream : instance.streams) {
                if (instance.exhausted) stream = VertexStream{};
                else stream.clear();
            }
        }
        if (stats != nullptr) {
            stats->has_bounds = bounds.valid;
            stats->bounds_min = bounds.minimum;
            stats->bounds_max = bounds.maximum;
        }
        return;
    }
    build_streams(instance, camera, instance.brightness, stats);
}

void EffectRegistry::build_streams(Instance& instance, const CameraFrame& camera, const float brightness,
                                   EffectFrameStats* const stats) const {
    const auto live = instance.cpu.particles();
    instance.bucket_visits = instance.stream_visits = 0;
    const bool room = instance.make_draw_room(detail_.heat);
    instance.kept_frame = !room;
    if (room) {
        instance.built_camera = camera;
        instance.camera_uses = {};
        instance.render_active.clear();
    } else instance.dirty = true;
    if (room && instance.bucket_particles) {
        for (auto& bucket : instance.particle_buckets) bucket.clear();
        for (const Particle& particle : live) {
            ++instance.bucket_visits;
            if (particle.emitter_index >= instance.plans.size() || !particle.draw_eligible) continue;
            const auto& plan = instance.plans[particle.emitter_index];
            if (!plan.drawable || (!detail_.heat && plan.phase == DrawPhase::heat)) continue;
            instance.particle_buckets[particle.emitter_index].push_back(&particle);
        }
    }
    for (std::size_t index = 0; index < instance.plans.size(); ++index) {
        VertexStream& stream = instance.streams[index];
        if (room) stream.clear();
        // PS-34: heat phase admission is independent of the ordinary slot mask.
        const auto& plan = instance.plans[index];
        if (room && !live.empty() && plan.drawable && (detail_.heat || plan.phase != DrawPhase::heat)) {
            const bool rows = instance.resources[index].rows;
            const CameraUse uses = camera_use(plan, rows);
            instance.camera_uses.position |= uses.position;
            instance.camera_uses.axes |= uses.axes;
            auto* const timing = measure_ ? &instance.stream_timing : nullptr;
            if (instance.bucket_particles) {
                const auto& selected = instance.particle_buckets[index];
                instance.stream_visits += selected.size();
                if (!selected.empty()) {
                    if (rows) build_rows_subset(plan, selected, camera, stream, timing, brightness);
                    else build_stream_subset(plan, selected, camera, stream, timing, brightness);
                }
            } else {
                instance.stream_visits += live.size();
                if (rows) build_rows(plan, live, camera, stream, timing, brightness);
                else build_stream(plan, live, camera, stream, timing, brightness);
            }
        }
        if (instance.resources[index].id != 0U && stream.has_geometry()) {
            if (room) instance.render_active.push_back(index);
            // Inside a deferred-upload scope only the last build of the frame is committed, so its
            // bytes are packed once at the scope's exit (commit_pending_uploads), not in every pass.
            if (upload_scopes_ == 0) {
                Measure timer(measure_ ? &instance.packing_ms : nullptr);
                backend_->prepare_emitter(instance.resources[index].id, stream);
            }
        }
        // Only terminal CPU lifecycles relinquish reusable stream capacity.
        // A temporary gap keeps it for the next burst, with identical RNG/age.
        if (instance.exhausted) stream = VertexStream{};
        if (stream.vertices.empty()) {
            stream.axis_samples = stream.axis_reversed = 0;
            stream.axis_max_sine_error = 0;
        }
        if (stats == nullptr) continue;
        const bool drawn = instance.resources[index].id != 0U;
        EmitterFrameStats& emitter = stats->emitters[index];
        emitter.axis_samples = stream.axis_samples;
        emitter.axis_max_sine_error = stream.axis_max_sine_error;
        emitter.axis_reversed = stream.axis_reversed;
        emitter.quads = stream.quads + stream.instanced_rows; // an instanced row is one quad
        emitter.triangles = stream.triangles;
        emitter.maximum_alpha = stream.maximum_alpha;
        if (stream_hashes_) {
            emitter.hash = stream_hash(stream);
            stats->hash = stream_hash(stream, stats->hash);
        }
        emitter.drawn = drawn;
        if (drawn && stream.has_geometry()) {
            if (!stats->has_bounds) {
                stats->bounds_min = stream.bounds_min;
                stats->bounds_max = stream.bounds_max;
                stats->has_bounds = true;
            } else {
                stats->bounds_min = {std::min(stats->bounds_min.x, stream.bounds_min.x),
                    std::min(stats->bounds_min.y, stream.bounds_min.y),
                    std::min(stats->bounds_min.z, stream.bounds_min.z)};
                stats->bounds_max = {std::max(stats->bounds_max.x, stream.bounds_max.x),
                    std::max(stats->bounds_max.y, stream.bounds_max.y),
                    std::max(stats->bounds_max.z, stream.bounds_max.z)};
            }
        }
    }
    if (stats == nullptr) return;
    stats->detached = instance.cpu.detached();
    stats->finished = instance.cpu.finished();
}

bool EffectRegistry::is_clean(const Instance& instance) const noexcept {
    // A frame set after the last follow (a zero-delta advance builds without following) still
    // owes linked particles their move, which only the rebuild in present applies.
    return !instance.dirty && !instance.frame_dirty && instance.built_environment == environment_
        && !instance.pending_upload && instance.cpu.emitter_followed();
}

bool EffectRegistry::follow_only(const Instance& instance) const noexcept {
    return !instance.dirty && instance.frame_dirty && instance.built_environment == environment_
        && !instance.pending_upload;
}

bool EffectRegistry::keeps_streams(Instance& instance, const CameraFrame& camera) const noexcept {
    if (instance.dirty || instance.pending_upload || instance.built_resubmits != resubmits_) return false;
    // The particles are those of the last build, so its bounds and its finished state still hold. Outside the view
    // they may have followed their emitter since; follow() grew the bounds with them.
    const bool visible = intersects(instance.bounds, culling_);
    const bool prepared = !culling_.enabled || (visible && !instance.cpu.finished());
    if (prepared != instance.prepared) return false;
    if (prepared && !instance.cpu.particles().empty()) {
        const CameraFrame& built = instance.built_camera;
        // Every builder refuses a nonfinite camera in its own way, so nothing is claimed about one.
        const auto known = [](const CameraFrame& frame) { return finite(frame.position) && finite(frame.right) && finite(frame.up); };
        if (!known(built) || !known(camera) || built.collect_axis_diagnostics != camera.collect_axis_diagnostics
            || (instance.camera_uses.position && !same_bits(built.position, camera.position))
            || (instance.camera_uses.axes && !(same_bits(built.right, camera.right) && same_bits(built.up, camera.up)))) return false;
    }
    instance.visible = visible;
    return true;
}

std::size_t EffectRegistry::follow(Instance& instance) {
    ParticleBounds grown = instance.bounds;
    if (!instance.prepared && grown.valid) grown.valid = instance.cpu.grow_for_follow(grown.minimum, grown.maximum);
    const std::size_t moved = instance.cpu.follow_emitter();
    // Invalid bounds count as in view (intersects), so an outline that is not known asks for a build.
    if (moved != 0) instance.bounds = grown;
    return moved;
}

EffectRegistry::Kept EffectRegistry::keep_present(Instance& instance, const CameraFrame& camera) const {
    instance.apply_frame();
    // An emitter already followed to this very frame would carry its linked particles nowhere.
    if (clean_present_ && !instance.frame_dirty && instance.cpu.emitter_followed() && keeps_streams(instance, camera))
        return Kept::camera;
    const std::size_t moved = follow(instance);
    if (!clean_present_) return Kept::no;
    if (moved != 0) return !instance.prepared && keeps_streams(instance, camera) ? Kept::unseen : Kept::no;
    // The frame moved but nothing lives in it: the streams of the last build still stand.
    if (follow_only(instance)) return Kept::unmoved;
    return keeps_streams(instance, camera) ? Kept::camera : Kept::no;
}

void EffectRegistry::finish_kept(Instance& instance, const Kept kept) {
    instance.frame_dirty = false;
    if (kept == Kept::unmoved) {
        ++work_.presents_unmoved;
        return;
    }
    instance.built_environment = environment_;
    // The kept streams stay submitted, which admits the next update as handing them over again would.
    admit_render(instance);
    if (kept == Kept::update) {
        ++work_.updates_deferred;
        ++work_.updates_kept;
    } else if (kept == Kept::unseen) ++work_.presents_unseen;
    else ++work_.presents_camera;
}

void EffectRegistry::admit_render(Instance& instance) noexcept {
    if (!instance.prepared || instance.render_active.empty()) return;
    // build_streams records only nonempty uploads, then clears the
    // geometry of an exhausted system. A hidden present leaves the
    // previous admission latched until the next step consumes it.
    if (!instance.exhausted) instance.was_rendered = true;
    else {
        for (const auto index : instance.render_active) {
            if (instance.streams[index].has_geometry()) instance.was_rendered = true;
        }
    }
}

void EffectRegistry::upload(Instance& instance, const bool stepped, const bool hashed) {
    Measure commit_time(measure_?&timings_.commit_ms:nullptr);
    // A pending upload prevents a clean present until the final geometry is committed.
    instance.dirty = instance.kept_frame;
    instance.frame_dirty = false;
    instance.built_environment = environment_;
    instance.built_resubmits = resubmits_;
    work_.particle_bucket_visits += instance.bucket_visits;
    work_.stream_particle_visits += instance.stream_visits;
    if (measure_) {
        auto& stages = instance.measured_on_main ? timings_.main_stages_ms : timings_.worker_stages_ms;
        stages[0] += instance.cpu.phase_ms()[0];
        stages[1] += instance.cpu.phase_ms()[1];
        stages[2] += instance.stream_timing.sort_ms;
        stages[3] += std::max(0.0, instance.build_ms - instance.stream_timing.sort_ms - instance.packing_ms
            - (stepped ? 0.0 : instance.cpu.phase_ms()[1]));
        stages[4] += instance.packing_ms;
    }
    backend_->record_group_work(instance.visible, instance.prepared, stepped && instance.stepped);
    work_.groups_visible += instance.visible ? 1U : 0U;
    work_.groups_prepared += instance.prepared ? 1U : 0U;
    if (stepped && instance.deferred) ++work_.updates_deferred;
    if (stepped) { if (instance.stepped) ++work_.steps; }
    else ++work_.presents;
    if (instance.pending_geometry) {
        // PS-38 requires a successful submission for the next update. Do not
        // consult render_active here: those entries belong to an older sample.
        instance.was_rendered = true;
        instance.pending_upload = true;
        return;
    }
    if (instance.prepared) {
        work_.streams_built += instance.plans.size();
        if (hashed) work_.streams_hashed += instance.plans.size();
    }
    // Preserve the logical render-admission feedback between catch-up samples.
    // Delaying the backend submission must not change PS-38 CPU update admission.
    admit_render(instance);
    if (upload_scopes_ != 0) {
        instance.pending_upload = true;
        return;
    }
    commit_upload(instance);
}

void EffectRegistry::commit_upload(Instance& instance) {
    // Workers establish empty streams; only this ordered main-thread commit
    // changes residency. Notify once per empty span and once on a later
    // terminal upgrade, including groups outside render preparation.
    // A prepared, nonexhausted build lists every drawable stream in
    // increasing plan order. Walk its gaps without touching vertex buffers.
    // Culled builds can retain an earlier list, exhausted ones reset streams.
    const bool active_exact = instance.prepared && !instance.exhausted;
    if ((instance.prepared || instance.cpu.particles().empty())
        && (!active_exact || instance.render_active.size() != instance.resources.size())) {
        std::size_t active{};
        for (std::size_t index = 0; index < instance.resources.size(); ++index) {
            if (active_exact && active < instance.render_active.size() && instance.render_active[active] == index) {
                ++active;
                continue;
            }
            auto& resource = instance.resources[index];
            if (resource.id == 0U || (resource.empty && (!instance.exhausted || resource.terminal))
                || (!active_exact && instance.streams[index].has_geometry())) continue;
            backend_->empty_emitter(resource.id, instance.exhausted);
            resource.empty = true;
            resource.terminal = instance.exhausted;
        }
    }
    // PS-39: hide retained geometry when culled; re-entry rebuilds it before
    // restoring visibility. Backend calls remain in caller order.
    if (!instance.prepared) {
        if (instance.backend_visible) {
            for (const auto& resource : instance.resources)
                if (resource.id != 0U) backend_->set_emitter_visible(resource.id, false);
            instance.backend_visible = false;
        }
        return;
    }
    for (const std::size_t index : instance.render_active) {
        const std::uint64_t deferred = backend_->deferred_updates();
        auto& resource = instance.resources[index];
        backend_->update_emitter(resource.id, instance.streams[index]);
        // Held back by a retry backoff: the next present builds and submits this instance again.
        if (backend_->deferred_updates() != deferred) instance.dirty = true;
        resource.empty = resource.terminal = false;
        if (!instance.backend_visible) backend_->set_emitter_visible(resource.id, true);
        if (!instance.was_rendered && (active_exact || instance.streams[index].has_geometry()))
            instance.was_rendered = true;
        ++work_.uploads;
    }
    instance.backend_visible = true;
}

core::Result<void> EffectRegistry::release(const EffectHandle handle) {
    const auto position = slot_index(handle);
    if (position == instances_.size()) return core::Result<void>::failure(unknown(handle));
    auto& slot = instances_[position];
    auto& instance = *slot.owner;
    for (const auto& resource : instance.resources) {
        if (resource.id == 0U) continue;
        backend_->destroy_emitter(resource.id);
        --live_resources_;
    }
    if (instance.telemetry) {
        ++instance.telemetry->released;
        for (std::size_t index = 0; index < instance.telemetry->retired_dropped.size(); ++index) {
            auto& total = instance.telemetry->retired_dropped[index];
            total += std::min(instance.cpu.emitter_dropped(index), std::numeric_limits<std::size_t>::max() - total);
        }
    }
    std::fill(instance.resources.begin(), instance.resources.end(), Instance::Resource{});
    if (instance.charged_bytes != 0 || instance.admitted_definition) {
        admission_.live_bytes -= instance.charged_bytes;
        if (instance.admitted_definition) {
            admission_.idle_bytes += instance.charged_bytes;
            idle_.push_back(std::move(slot.owner));
        } else {
            budget_->release(ResourceKind::cpu_effect, instance.charged_bytes);
        }
    }
    // Release the payload immediately. Moving every later owner on every retirement
    // is quadratic during a burst. Trim free tail slots (including during teardown)
    // and compact only once a quarter of the vector is vacant. Live objects stay put.
    slot.owner.reset();
    ++retired_slots_;
    while (!instances_.empty() && !instances_.back().owner) {
        instances_.pop_back();
        --retired_slots_;
    }
    if (retired_slots_ > instances_.size() / 4) {
        std::erase_if(instances_, [](const LiveSlot& entry) { return !entry.owner; });
        lookup_.fill({});
        for (std::size_t index = 0; index < instances_.size(); ++index) index_slot(index);
        retired_slots_ = 0;
    }
    return core::Result<void>::success();
}

core::Result<EffectDetachState> EffectRegistry::detach(const EffectHandle handle) {
    Instance* const found = find(handle);
    if (found == nullptr) return core::Result<EffectDetachState>::failure(unknown(handle));
    if (!found->leave_particles) {
        // The source drops its last reference here, deleting every emitter.
        auto released = release(handle);
        if (!released) return core::Result<EffectDetachState>::failure(released.error());
        return core::Result<EffectDetachState>::success(EffectDetachState::released);
    }
    found->dirty = true;
    found->cpu.detach();
    return core::Result<EffectDetachState>::success(EffectDetachState::draining);
}

core::Result<void> EffectRegistry::stop_emission(const EffectHandle handle) {
    Instance* const found = find(handle);
    if (found == nullptr) return core::Result<void>::failure(unknown(handle));
    found->dirty = true;
    found->cpu.detach();
    return core::Result<void>::success();
}

const std::vector<EmitterRenderPlan>* EffectRegistry::plans(const EffectHandle handle) const {
    const Instance* const instance = find(handle);
    return instance != nullptr ? &instance->plans : nullptr;
}

std::size_t EffectRegistry::reserved_particles(const EffectHandle handle) const {
    const auto* instance = find(handle);
    if (!instance) return 0;
    std::size_t reserved{};
    for (const auto& capacity : instance->cpu.emitter_capacities()) reserved += capacity.reserved;
    return reserved;
}

std::span<const EmitterCapacity> EffectRegistry::emitter_capacities(const EffectHandle handle) const {
    const auto* instance = find(handle);
    return instance ? instance->cpu.emitter_capacities() : std::span<const EmitterCapacity>{};
}

std::size_t EffectRegistry::live_effects() const noexcept { return instances_.size() - retired_slots_; }
std::size_t EffectRegistry::live_backend_resources() const noexcept { return live_resources_; }
bool EffectRegistry::exhausted(const EffectHandle handle) const noexcept {
    const auto* instance = find(handle);
    return instance != nullptr && instance->cpu.exhausted();
}
std::span<const core::Diagnostic> EffectRegistry::diagnostics() const noexcept { return diagnostics_; }

} // namespace eawr::presentation::particles
