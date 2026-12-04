#pragma once

#include <godot_cpp/classes/node3d.hpp>

#include <memory>
#include <optional>
#include <string>

namespace eawr::presentation::godot_backend {

// A self-contained viewer mode (`--eawr-shader-probe <report.json>`, #3824) that mounts the launch chain (the same
// `--eawr-game-root` / `--eawr-mod-root` shape as the unit mode), scans every winning model's visible surfaces by
// header, and writes one JSON: per (layer, shader) use the route without translation (hand adapter, planet,
// environment, intentional skip, missing effect, unhandled) and, with `--eawr-shader-translation`, the translator's
// answer on the same use (admitted variants, the program-level provider refusal, the refusal diagnostics) beside the
// per-effect activation results. It draws nothing. Fog and palette-skinning refusals are per surface and are listed as
// not evaluated.
class ShaderProbeMode final {
public:
    [[nodiscard]] static bool requested();

    ShaderProbeMode(); // parses its own command line
    ~ShaderProbeMode();
    ShaderProbeMode(const ShaderProbeMode&) = delete;
    ShaderProbeMode& operator=(const ShaderProbeMode&) = delete;

    // Runs the whole probe and writes the report. False: it failed (the report says why when it could be written).
    [[nodiscard]] bool ready(godot::Node3D& host);
    // The probe is finished once ready() returned; the exit code of the run.
    [[nodiscard]] std::optional<int> process();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
