#pragma once

#include <cstdint>
#include <optional>

namespace eawr::presentation::animation {

inline constexpr std::uint32_t land_clip_subdivisions = 1024;
// Sample only the interval anchored at the member's published tick. A skipped
// projectile birth still needs that tick's bone pose for its muzzle lookup.
[[nodiscard]] double land_clip_fraction(double presented_tick, std::uint64_t tick, std::uint64_t shot_step) noexcept;
// WLAN-02. Use one whole step to commit playback, or a fraction of that
// same quantized step to draw between commits.
[[nodiscard]] std::uint64_t land_clip_position(std::uint64_t position, std::uint32_t frames,
    float fps, float rate, bool loop, double ticks) noexcept;
[[nodiscard]] inline float land_outgoing_weight(std::uint64_t elapsed, std::uint64_t duration, double fraction) noexcept {
    if (elapsed >= duration) return 0.0F;
    return 1.0F - static_cast<float>(static_cast<double>(elapsed) + fraction) / static_cast<float>(duration);
}

// WLAN-01..06, 10..12. The caller supplies published motion and authored values.
enum class LandClip { idle, move, walk, crouch, start, stop, turn_left, turn_right,
    turn_left_quarter, turn_right_quarter, turn_left_half, turn_right_half,
    turn_left_begin, turn_right_begin, turn_left_end, turn_right_end, attack, attack_idle, crouch_idle };
enum class LandMotion { stopped, starting, moving, turning, stopping };
enum class LandStartFrame { random, zero, carried, normalized };
enum class LandTurnPhase { main, begin, end };
[[nodiscard]] LandClip land_turn_end(LandClip active) noexcept;
[[nodiscard]] LandTurnPhase land_turn_phase(LandTurnPhase phase, bool was_turning, bool turning,
    bool finished, LandMotion motion, float speed) noexcept;
inline constexpr std::uint32_t land_no_shot = 0xFFFFFFFFu;
// The ATTACKIDLE fallback hold in 30 Hz ticks for units without body aim.
inline constexpr std::uint32_t land_attack_hold_ticks = 90;

// Q5. One committed step per motion sample, independent of render frequency.
// No override until a visible bearing exists. Directions are planar, in world
// space for the shot or target and in asset space for the posed muzzle's +X.
struct LandAimDirection { double x{}, y{}; };
[[nodiscard]] std::optional<float> land_aim_yaw(std::optional<float> previous, float movement_yaw,
    float degrees_per_tick, bool moving, LandAimDirection bearing, LandAimDirection muzzle) noexcept;
struct LandClipInputs {
    [[nodiscard]] bool turns_left() const noexcept;
    // WLAN-01 and LSL-02: the rates below compare XML speeds in authored units per frame.
    void set_linear_speeds(float world_speed, float world_maximum, float land_multiplier, std::uint32_t logical_fps) noexcept;
    LandMotion motion{LandMotion::stopped};
    LandClip active{LandClip::idle};
    LandTurnPhase turn_phase{LandTurnPhase::main};
    float speed{}, maximum_speed{}, turn_fraction{}, heading_degrees{}, turn_duration{};
    float move_speed{}, walk_speed{}, crouch_speed{}, rotation_speed{}, stopped_turn_rate{};
    float cutoff{}, move_blend{}, crouch_blend{}, squad_move_blend{}, squad_crouch_blend{};
    float infantry_turn_blend{}, idle_walk_blend{}, crouch_idle_walk_blend{};
    float cycle_phase{}; // normalized movement position for the stop-region choice
    std::uint32_t stop_clip_count{};
    std::uint32_t stop_variant{}; // one based when the simulation has committed a stride region
    bool bike{}, walk_transition{}, pre_turn{}, spread_out{}, team{}, has_walk{}, has_crouch{}, has_turn{}, blending{}, stop_point{};
    std::uint8_t pivot_clip{}; // LR13-16: committed step, or zero for the viewer fallback
    bool has_crouch_idle{}, turn_finished{}, aligning_start{}, infantry{};
    // UA-04 on land (presentation only): ticks since this member's weapon last fired (land_no_shot: never), whether its
    // ATTACK clip has played to its end, which attack clips its model has, and the blend into ATTACK and ATTACKIDLE.
    std::uint32_t ticks_since_shot{land_no_shot};
    float attack_blend{}, attack_idle_blend{};
    bool attack_finished{}, has_attack{}, has_attack_idle{}, barrage{};
};
struct LandClipChoice {
    LandClip kind{LandClip::idle};
    float rate{1}, blend_seconds{};
    LandStartFrame start_frame{LandStartFrame::random};
    bool loop{true};
    std::uint32_t stop_index{}; // zero-based MOVE_END variant
};
// UA-04. Body weapons with a visible-target check supply its result. Other
// members retain the timed stance.
[[nodiscard]] LandClipChoice select_land_clip(const LandClipInputs& input,
    std::optional<bool> tracking = std::nullopt) noexcept;
// #6976 B: the speed the clip choice and its rate read: the squad's (steady) speed while the squad moves, else the member's own
// (no squad, or a halted squad whose members still walk to their slots).
[[nodiscard]] float land_clip_speed(float member_speed, float team_speed, bool has_team_speed) noexcept;
[[nodiscard]] float land_bike_roll(float current, float rate, float limit, LandClip active) noexcept;
// LR6-22: a land flyer's bank in degrees after one logical frame that turned by `turn_degrees` (positive: left). It rolls
// into the turn by the fraction of the available turn used, at most one roll step.
[[nodiscard]] float land_flyer_roll(float current, float rate, float limit, float turn_degrees, float max_turn) noexcept;
// D-9: a presentation estimate from committed turns per tick and maximum turns per second.
[[nodiscard]] float land_turn_fraction(float facing_delta, float turn_rate_limit, float ticks_per_second) noexcept;
} // namespace eawr::presentation::animation
