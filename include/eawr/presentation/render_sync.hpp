#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ostream>

namespace eawr::presentation::render_sync {

// Frame-time attribution of the calls that make the main thread wait for the render thread (Godot prints
// "Call to RenderingServerDefault::<name> causing RenderingServer sync" for each). A development measurement
// (--eawr-perf-trace, docs/performance/render-sync.md): it reads a clock around the call and never changes what
// is sent, a snapshot or a hash. Each site records its calls and the wall-clock time the caller spent inside
// them in the current frame; the perf trace resets `frame` when it starts a frame and writes it at the end.
enum class Site : std::uint8_t {
    // Enclosing (not a sync): the whole of one mesh upload (every surface of a model), so a frame's sync share
    // of its uploads can be read as upload_surface_count + upload_mesh_check over upload_mesh.
    upload_mesh,
    upload_surface_count,  // the surface-count query after each added surface
    upload_mesh_check,     // the surface-count query that proves a mesh kept at least one surface
    fog_set_surface,       // the surface-count query of a fog material swap
    fog_evidence,          // the surface-count query of the fog consumer evidence read-back
    instance_surfaces,     // the surface-count query of an instance's render category bookkeeping
    shader_parameter_list, // the reflected uniform list of a compiled shader
    count
};
inline constexpr std::array names{"upload_mesh", "upload_surface_count", "upload_mesh_check", "fog_set_surface",
    "fog_evidence", "instance_surfaces", "shader_parameter_list"};
static_assert(names.size() == static_cast<std::size_t>(Site::count));

// Relaxed atomics: the sites run on the presentation thread, but a count read from a worker must never tear.
struct Counts final {
    std::atomic<std::uint64_t> calls{};
    std::atomic<std::uint64_t> ns{};
};
struct Sample final {
    std::array<Counts, static_cast<std::size_t>(Site::count)> sites{};
    void clear() noexcept {
        for (auto& site : sites) {
            site.calls.store(0, std::memory_order_relaxed);
            site.ns.store(0, std::memory_order_relaxed);
        }
    }
};
inline Sample frame{}, total{};

inline void record(const Site site, const std::uint64_t ns) noexcept {
    const auto index = static_cast<std::size_t>(site);
    for (Sample* sample : {&frame, &total}) {
        sample->sites[index].calls.fetch_add(1, std::memory_order_relaxed);
        sample->sites[index].ns.fetch_add(ns, std::memory_order_relaxed);
    }
}

// Times one call (or one enclosing block) into `site`.
class Scope final {
public:
    explicit Scope(const Site site) noexcept : site_(site), began_(std::chrono::steady_clock::now()) {}
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() {
        record(site_, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - began_).count()));
    }

private:
    Site site_;
    std::chrono::steady_clock::time_point began_;
};

inline void write_csv_header(std::ostream& out) {
    for (const auto name : names) out << ",rsync_" << name << "_calls,rsync_" << name << "_ms";
}
inline void write_csv_row(std::ostream& out, const Sample& sample) {
    for (const auto& site : sample.sites)
        out << ',' << site.calls.load(std::memory_order_relaxed) << ','
            << static_cast<double>(site.ns.load(std::memory_order_relaxed)) / 1.0e6;
}

} // namespace eawr::presentation::render_sync
