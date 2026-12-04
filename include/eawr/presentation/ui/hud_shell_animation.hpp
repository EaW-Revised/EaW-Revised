#pragma once

// The galactic HUD shell's clip on a new advisor message (#9289; behaviour note WGP-127: the accepted advisor
// popup "requests the current galactic/tactical shell animation", ordinary and urgent entries alike).
// Engine-free. The clip is the shell model's own first idle clip, `<model stem>_idle_00.ala` (the corpus naming
// the catalogue gives no other name for); its tracks bind to the shell's own bones by name and index, so a mod
// that replaces the shell plays its own clip and a shell without a usable clip stays static.
//
// Retail (debug-build capture, GTX rig 12-03, out/pw/9289-advisor-droid/retail.md): the clip starts on the first frame of
// the popup, plays once and holds no loop, and a popup accepted while it plays starts it again from the start.

#include "eawr/assets/assets.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::presentation::ui {

// `data/art/models/<stem>.alo` -> `data/art/models/<stem>_idle_00.ala`.
[[nodiscard]] std::string shell_clip_path(std::string_view model_logical_path);

// Where a clip is, in seconds since the last request. Pure: no assets, so the trigger rules test on their own.
class ShellClipPlayback final {
public:
    // A clip of `duration_seconds`; 0 (or less) means there is no clip and request() does nothing.
    void configure(double duration_seconds) noexcept;
    // An accepted advisor popup: (re)start from the first frame. Counted.
    void request() noexcept;
    // Wall-clock seconds. True when the pose differs from the last advance: playing, or the step that ends the clip.
    bool advance(double seconds) noexcept;
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] double time() const noexcept { return time_; }
    [[nodiscard]] double duration() const noexcept { return duration_; }
    // Popups that started the clip (a request while a clip plays counts again), and the clips that ran to the end.
    [[nodiscard]] std::uint64_t requests() const noexcept { return requests_; }
    [[nodiscard]] std::uint64_t completed() const noexcept { return completed_; }

private:
    double duration_{};
    double time_{};
    bool active_{};
    bool pending_pose_{};
    std::uint64_t requests_{};
    std::uint64_t completed_{};
};

struct ShellAnimationCreated;

class ShellAnimation final {
public:
    using Created = ShellAnimationCreated;
    // `model_path` is the shell's logical model path, `model` its loaded model. Never an error: no clip is a notice.
    [[nodiscard]] static Created create(const vfs::Vfs& filesystem, std::string_view model_path, assets::Model model);
    // The same for a clip already read: binds it to `model` (a clip without frames, or one that does not bind, is a notice).
    [[nodiscard]] static Created bind(assets::Model model, const assets::Animation& clip, std::string clip_path);

    ShellAnimation(ShellAnimation&&) noexcept;
    ShellAnimation& operator=(ShellAnimation&&) noexcept;
    ~ShellAnimation();

    [[nodiscard]] ShellClipPlayback& playback() noexcept { return playback_; }
    [[nodiscard]] const ShellClipPlayback& playback() const noexcept { return playback_; }
    [[nodiscard]] const std::string& clip_path() const noexcept { return clip_path_; }

    // The shell's anchors at the playback's time while a clip plays, the model's own (bind) anchors when it is idle.
    [[nodiscard]] core::Result<data::ui::ShellAnchorLoad> anchors() const;

    // The triangles of the shell mesh named `name` (ASCII case-insensitive) in the pose `anchors()` returned.
    [[nodiscard]] static const std::vector<data::ui::ShellTriangle>* triangles(
        const data::ui::ShellAnchors& anchors, std::string_view name) noexcept;

private:
    ShellAnimation(assets::Model model, animation::Player player, std::string clip_path, double duration);

    assets::Model model_;
    animation::Player player_;
    std::string clip_path_;
    ShellClipPlayback playback_;
};

struct ShellAnimationCreated {
    std::optional<ShellAnimation> animation;
    // Why the shell stays static (no clip file, a clip that does not bind to the shell): one notice for the caller.
    std::optional<core::Diagnostic> notice;
};

} // namespace eawr::presentation::ui
