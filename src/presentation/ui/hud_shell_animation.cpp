#include "eawr/presentation/ui/hud_shell_animation.hpp"

#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/hud.hpp"

#include <algorithm>
#include <utility>

namespace eawr::presentation::ui {
namespace {

constexpr std::string_view clip_unavailable = "EAWR-UI-0324"; // the shell has no clip to play on an advisor message

core::Diagnostic notice(std::string message, std::string path) {
    core::Diagnostic out;
    out.code = std::string(clip_unavailable);
    out.severity = core::Severity::warning;
    out.message = std::move(message);
    out.logical_path = std::move(path);
    return out;
}

} // namespace

std::string shell_clip_path(const std::string_view model_logical_path) {
    const auto dot = model_logical_path.find_last_of('.');
    const auto slash = model_logical_path.find_last_of("/\\");
    const bool has_extension = dot != std::string_view::npos && (slash == std::string_view::npos || dot > slash);
    return std::string(has_extension ? model_logical_path.substr(0, dot) : model_logical_path) + "_idle_00.ala";
}

void ShellClipPlayback::configure(const double duration_seconds) noexcept {
    duration_ = duration_seconds > 0.0 ? duration_seconds : 0.0;
    time_ = 0.0;
    active_ = false;
    pending_pose_ = false;
}

void ShellClipPlayback::request() noexcept {
    if (duration_ <= 0.0) return;
    ++requests_;
    time_ = 0.0;
    active_ = true;
    pending_pose_ = true;
}

bool ShellClipPlayback::advance(const double seconds) noexcept {
    if (!active_) {
        const bool changed = pending_pose_;
        pending_pose_ = false;
        return changed;
    }
    time_ += seconds > 0.0 ? seconds : 0.0;
    pending_pose_ = false;
    if (time_ >= duration_) {
        time_ = duration_;
        active_ = false;
        ++completed_;
    }
    return true;
}

ShellAnimation::ShellAnimation(assets::Model model, animation::Player player, std::string clip_path,
                               const double duration)
    : model_(std::move(model)), player_(std::move(player)), clip_path_(std::move(clip_path)) {
    playback_.configure(duration);
}
ShellAnimation::ShellAnimation(ShellAnimation&&) noexcept = default;
ShellAnimation& ShellAnimation::operator=(ShellAnimation&&) noexcept = default;
ShellAnimation::~ShellAnimation() = default;

ShellAnimationCreated ShellAnimation::create(const vfs::Vfs& filesystem, const std::string_view model_path,
                                               assets::Model model) {
    Created out;
    std::string path = shell_clip_path(model_path);
    auto clip = assets::load_animation(filesystem, path);
    if (!clip) {
        out.notice = notice("the shell's idle clip is unavailable; the HUD stays static on advisor messages ("
            + core::format_diagnostic(clip.error()) + ")", path);
        return out;
    }
    return bind(std::move(model), clip.value(), std::move(path));
}

ShellAnimationCreated ShellAnimation::bind(assets::Model model, const assets::Animation& clip, std::string path) {
    Created out;
    if (clip.playable_frame_count == 0 || !(clip.duration_seconds > 0.0F)) {
        out.notice = notice("the shell's idle clip has no playable frames; the HUD stays static on advisor messages", path);
        return out;
    }
    auto player = animation::Player::create(model, &clip);
    if (!player) {
        out.notice = notice("the shell's idle clip does not bind to the shell model; the HUD stays static on advisor messages ("
            + core::format_diagnostic(player.error()) + ")", path);
        return out;
    }
    out.animation.emplace(ShellAnimation(std::move(model), std::move(player).value(), std::move(path),
        static_cast<double>(clip.duration_seconds)));
    return out;
}

core::Result<data::ui::ShellAnchorLoad> ShellAnimation::anchors() const {
    if (!playback_.active() && playback_.time() <= 0.0)
        return core::Result<data::ui::ShellAnchorLoad>::success(data::ui::shell_anchors(model_));
    if (!playback_.active() && playback_.time() >= playback_.duration())
        return core::Result<data::ui::ShellAnchorLoad>::success(data::ui::shell_anchors(model_));
    return animated_shell_anchors(model_, player_,
        {static_cast<float>(playback_.time()), animation::PlaybackMode::clamp, 0.0F});
}

const std::vector<data::ui::ShellTriangle>* ShellAnimation::triangles(const data::ui::ShellAnchors& anchors,
                                                                      const std::string_view name) noexcept {
    const auto* anchor = anchors.find(name);
    return anchor == nullptr ? nullptr : &anchor->triangles;
}

} // namespace eawr::presentation::ui
