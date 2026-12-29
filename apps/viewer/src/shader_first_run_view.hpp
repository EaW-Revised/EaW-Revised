#pragma once
#include "shader_activation_owner.hpp"
#include "eawr/presentation/ui/shader_first_run.hpp"
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/progress_bar.hpp>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

// SAC-19..21: the `gaps` shader work of a start, spread over ordinary frames so the window keeps drawing and answering. The effect
// files are read on a worker thread; the translation runs on the main thread, one step a frame. The text on the startup
// picture appears only when there is real work that lasts. Only a start with `gaps` makes one of these.
class ShaderFirstRun final {
public:
    ShaderFirstRun(godot::Node3D& host, godot::CanvasLayer& picture, std::shared_ptr<const vfs::Vfs> mounted,
        std::vector<vfs::LayerRoot> roots, std::string profile, std::shared_ptr<GodotShaderCache> shaders);
    ~ShaderFirstRun(); // waits for the reading thread
    ShaderFirstRun(const ShaderFirstRun&) = delete;
    ShaderFirstRun& operator=(const ShaderFirstRun&) = delete;
    // Main thread, once a frame: true while it still needs frames.
    [[nodiscard]] bool step();
    // After step() returned false: the owner of the result, which has none when the player skipped.
    [[nodiscard]] ShaderActivationOwner& owner() noexcept { return owner_; }

private:
    enum class Phase { reading, translating, clearing, done };
    void advance();
    [[nodiscard]] bool step_for(std::chrono::milliseconds share);
    void finish();
    void show();
    void build();
    [[nodiscard]] bool skip_asked();
    godot::Node3D& host_;
    godot::CanvasLayer& picture_;
    std::shared_ptr<const vfs::Vfs> mounted_;
    std::vector<vfs::LayerRoot> roots_;
    std::string profile_;
    std::shared_ptr<GodotShaderCache> shaders_;
    ShaderActivationOwner owner_;
    std::chrono::steady_clock::time_point started_{std::chrono::steady_clock::now()};
    Phase phase_{Phase::reading};
    presentation::ui::ShaderFirstRunState state_;
    bool escape_was_down_{};
    // One log line at the end says how many frames the work took and the longest gap between two of them.
    std::uint64_t frames_{};
    std::chrono::steady_clock::time_point last_frame_{started_};
    std::chrono::steady_clock::duration longest_frame_{};
    // Evidence only: --eawr-shader-first-run-capture <dir> saves one picture of each step, --eawr-shader-first-run-skip <n> presses
    // the button once n effects are done.
    std::string capture_folder_;
    std::int64_t skip_at_{-1};
    std::string drawn_step_, captured_step_;
    std::chrono::steady_clock::time_point step_shown_{};
    void capture();
    godot::Control* panel_{}; // a child of the picture, null until there is something to show
    godot::Label* count_{};
    godot::ProgressBar* bar_{};
    godot::Button* skip_{};
    std::future<ShaderSelection> selection_; // last: its thread uses the members above
};

} // namespace eawr::presentation::godot_backend
