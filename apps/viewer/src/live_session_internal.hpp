#pragma once

#include "live_session_view.hpp"

namespace eawr::presentation::godot_backend::live_session_detail {

// How far a driven frame's presentation tick may sit from a capture tick it shows.
constexpr double capture_tolerance = 1.0e-6;

[[nodiscard]] std::string json(std::string_view text);
[[nodiscard]] std::optional<std::uint64_t> parse_u64(std::string_view text);
[[nodiscard]] std::optional<double> parse_double(const std::string& text);
[[nodiscard]] std::string lower_path(std::string_view text);
[[nodiscard]] float to_float(sim::math::Fixed value);
[[nodiscard]] std::string tag_text(const data::EffectiveObject& object, std::string_view tag);
[[nodiscard]] std::string space_model_path(const data::EffectiveObject& object);
[[nodiscard]] std::string battle_model_path(const data::EffectiveObject& object, bool land);

// During play the renderer's uploads must not wait on the main thread's behalf (GodotRenderer::set_play_uploads); the
// previous setting comes back when the scope ends, so nested scopes are safe.
class PlayUploads final {
public:
    PlayUploads(GodotRenderer* renderer, const bool on) : renderer_(on ? renderer : nullptr) {
        if (renderer_) { previous_ = renderer_->play_uploads(); renderer_->set_play_uploads(true); }
    }
    PlayUploads(const PlayUploads&) = delete;
    PlayUploads& operator=(const PlayUploads&) = delete;
    ~PlayUploads() { if (renderer_) renderer_->set_play_uploads(previous_); }
private:
    GodotRenderer* renderer_{};
    bool previous_{};
};

} // namespace eawr::presentation::godot_backend::live_session_detail
