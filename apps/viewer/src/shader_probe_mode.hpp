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
// per-effect activation results. With translation on it also loads every winning model and asks the renderer's own bind,
// for each visible (LOD-selected) surface, whether the translated material binds or why it refuses (`surfaces`): the
// effect-level `translated` route count only says the effect was admitted. It draws and uploads nothing. A fog-of-war
// context refuses every translated program (fog_variant) and is not simulated: the probe renderer runs fog off.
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
