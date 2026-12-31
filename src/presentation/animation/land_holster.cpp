#include "eawr/presentation/animation/land_holster.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace eawr::presentation::animation {
namespace {
[[nodiscard]] bool lists_behaviour(const std::string_view text, const std::string_view behaviour) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find_first_of(", \t\r\n", start), text.size());
        if (end > start && core::iequals(text.substr(start, end - start), behaviour)) return true;
        start = end + 1;
    }
    return false;
}

[[nodiscard]] float read_float(const std::string_view text) {
    const auto parsed = data::retail::float_value(text);
    return parsed ? static_cast<float>(static_cast<double>(parsed->value.raw()) / sim::math::Fixed::scale) : 0.0F;
}
} // namespace

HolsterVector holster_translation(const std::string_view text, HolsterVector earlier) noexcept {
    std::size_t start = 0;
    for (std::size_t axis = 0; axis < earlier.size(); ++axis) {
        start = text.find_first_not_of(" ,\t\n\r", start);
        if (start == std::string_view::npos) break;
        const std::size_t end = std::min(text.find_first_of(" ,\t\n\r", start), text.size());
        earlier[axis] = read_float(text.substr(start, end - start));
        start = end;
    }
    return earlier;
}

HolsterType holster_type(const data::EffectiveObject& object) {
    HolsterType type;
    // ML-24: a blank or placeholder variant LandBehavior keeps the inherited list.
    const auto land = object.single("LandBehavior");
    for (const auto* value : {object.value("Behavior"), land ? &*land : nullptr})
        if (value) type.holster = type.holster || lists_behaviour(value->value.raw_text, "HOLSTER_WEAPON");
    const auto field = [&](const std::string_view tag, const auto apply) {
        if (const auto value = object.single(tag)) {
            data::tag_trace::used(value->value);
            apply(value->value.raw_text);
        }
    };
    field("Holster_Weapon_Bone_Name", [&](const std::string_view text) {
        type.bone = std::string(core::trim_view(text, core::xml_whitespace));
    });
    field("Holster_Holstered_Bone_Translation", [&](const std::string_view text) {
        type.holstered = holster_translation(text, type.holstered);
    });
    field("Holster_Drawn_Bone_Translation", [&](const std::string_view text) {
        type.drawn = holster_translation(text, type.drawn);
    });
    field("Holster_Transition_Time_In_Secs", [&](const std::string_view text) { type.transition_seconds = read_float(text); });
    field("Holster_Minimum_Drawn_Time_In_Secs", [&](const std::string_view text) { type.minimum_drawn_seconds = read_float(text); });
    field("Holster_Disable_Engine_Loops", [&](const std::string_view text) {
        type.disable_engine_loops = data::retail::boolean(text).value_or(false);
    });
    return type;
}

std::int64_t holster_frames(const float seconds, const std::uint32_t ticks_per_second) noexcept {
    const float frames = static_cast<float>(ticks_per_second) * seconds;
    if (!std::isfinite(frames)) return frames > 0.0F ? std::numeric_limits<std::int32_t>::max() : std::numeric_limits<std::int32_t>::min();
    const double rounded = frames >= 0.0F ? std::floor(static_cast<double>(frames) + 0.5) : std::ceil(static_cast<double>(frames) - 0.5);
    return static_cast<std::int64_t>(std::clamp(rounded, static_cast<double>(std::numeric_limits<std::int32_t>::min()),
        static_cast<double>(std::numeric_limits<std::int32_t>::max())));
}

HolsterState::HolsterState(const HolsterType& type, const bool bone_found) noexcept
    : bone_(bone_found), engine_loops_blocked_(bone_found), offset_(type.holstered) {}

void HolsterState::move_bone(const std::uint64_t tick, const HolsterType& type) noexcept {
    if (!bone_ || (start_ == 0 && end_ == 0)) return;
    const auto now = static_cast<std::int64_t>(tick);
    float progress = static_cast<float>(now - start_) / static_cast<float>(end_ - start_);
    progress = progress < 0.0F ? 0.0F : std::min(1.0F, progress);
    const auto& from = drawn_ ? type.holstered : type.drawn;
    const auto& to = drawn_ ? type.drawn : type.holstered;
    for (std::size_t axis = 0; axis < offset_.size(); ++axis)
        offset_[axis] = (to[axis] - from[axis]) * progress + from[axis];
    if (end_ <= now) {
        start_ = end_ = 0;
        if (drawn_ && type.disable_engine_loops) engine_loops_blocked_ = false;
    }
}

std::optional<HolsterCue> HolsterState::service(const std::uint64_t tick, const HolsterType& type,
                                                const std::uint32_t ticks_per_second, const HolsterInputs& inputs) noexcept {
    // WLAN-27: release and catch set the bone silently. Neither is an ordinary
    // draw decision, and a transition interrupted by release must not resume.
    if (bone_ && (inputs.weapon_in_flight || in_flight_)) {
        in_flight_ = inputs.weapon_in_flight;
        drawn_ = !in_flight_;
        start_ = end_ = 0;
        offset_ = drawn_ ? type.drawn : type.holstered;
        return std::nullopt;
    }
    move_bone(tick, type);
    if (tick % holster_decision_ticks != 0) return std::nullopt;
    bool want = false;
    if (inputs.fighting()) {
        last_wanted_ = tick;
        want = true;
    } else if (drawn_) {
        want = static_cast<std::int64_t>(tick)
            < holster_frames(type.minimum_drawn_seconds, ticks_per_second) + static_cast<std::int64_t>(last_wanted_);
    }
    if (want == drawn_ || !bone_) return std::nullopt;
    start_ = static_cast<std::int64_t>(tick);
    end_ = holster_frames(type.transition_seconds, ticks_per_second) + start_;
    drawn_ = want;
    HolsterCue cue{tick, want ? HolsterCue::Kind::draw : HolsterCue::Kind::holster, false};
    if (!want && type.disable_engine_loops) {
        cue.stop_engine_loops = true;
        engine_loops_blocked_ = true;
    }
    return cue;
}

std::optional<HolsterVector> HolsterState::translation() const noexcept {
    if (!bone_) return std::nullopt;
    return offset_;
}

HolsterPhase HolsterState::phase() const noexcept {
    const bool moving = start_ != 0 || end_ != 0;
    if (drawn_) return moving ? HolsterPhase::drawing : HolsterPhase::drawn;
    return moving ? HolsterPhase::holstering : HolsterPhase::holstered;
}

} // namespace eawr::presentation::animation
