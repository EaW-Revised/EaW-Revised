#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::data {
struct EffectiveObject;
}

// Drawing and holstering a weapon on land (WLAN-20..26, legacy #11895). An object with the HOLSTER_WEAPON behaviour moves
// one bone of its model between two translations: a lightsaber hero's blade comes out when the hero fights and goes back
// some time after, with the on and off sounds. The rules are in docs/behaviour/walks/land-animation.md. Presentation
// only: nothing the simulation computes reads this state.
namespace eawr::presentation::animation {

using HolsterVector = std::array<float, 3>;

// WLAN-20: one Holster_*_Bone_Translation value. Tokens are split on spaces, commas, tabs and line breaks and read as
// floats (a token without a leading number reads 0); a value with fewer than three tokens keeps `earlier` for the rest.
[[nodiscard]] HolsterVector holster_translation(std::string_view text, HolsterVector earlier) noexcept;

// WLAN-20: what a type authors. The defaults are the original's for a type that leaves a tag out.
struct HolsterType final {
    bool holster{};          // HOLSTER_WEAPON in Behavior or LandBehavior
    std::string bone;        // Holster_Weapon_Bone_Name
    HolsterVector holstered{}; // Holster_Holstered_Bone_Translation
    HolsterVector drawn{};     // Holster_Drawn_Bone_Translation
    float transition_seconds{1.0F / 6.0F};
    float minimum_drawn_seconds{5.0F};
    bool disable_engine_loops{};
};
[[nodiscard]] HolsterType holster_type(const data::EffectiveObject& object);

// WLAN-21: seconds as logical frames, rounded to the nearest frame with halves away from zero.
[[nodiscard]] std::int64_t holster_frames(float seconds, std::uint32_t ticks_per_second) noexcept;

// WLAN-22: the decision runs on logical frames that are multiples of this.
inline constexpr std::uint64_t holster_decision_ticks = 15;

// WLAN-22: what makes the unit want its weapon at a decision frame.
struct HolsterInputs final {
    bool attack_target{};  // the unit's attack target, or its formation's
    bool berserker{};      // a Berserker rush of the unit is running
    bool attack_clip{};    // the unit's clip is an ATTACK or SPINMOVE clip
    bool hero_clash{};     // a hero clash holds the unit
    bool weapon_in_flight{}; // WLAN-27: from release through the last returning sample
    [[nodiscard]] bool fighting() const noexcept { return attack_target || berserker || attack_clip || hero_clash; }
};

enum class HolsterPhase : std::uint8_t { holstered, drawing, drawn, holstering };

// WLAN-23: a change starts at a decision frame and plays the type's draw or holster sound. A holster of a type with
// Holster_Disable_Engine_Loops also stops the unit's engine loops, each with its own fade.
struct HolsterCue final {
    enum class Kind : std::uint8_t { draw, holster };
    std::uint64_t tick{};
    Kind kind{Kind::draw};
    bool stop_engine_loops{};

    friend bool operator==(const HolsterCue&, const HolsterCue&) = default;
};

// One unit's weapon. The view creates it when the unit appears and services it on every logical frame in order.
class HolsterState final {
public:
    // WLAN-20: set up holstered. Only with the bone found does the bone take the holstered translation, and then the
    // engine loops are blocked until a draw ends (WLAN-25); without the bone nothing here ever changes.
    HolsterState(const HolsterType& type, bool bone_found) noexcept;

    // One frame: the bone first moves along a running change (WLAN-24), then on a decision frame the unit decides
    // (WLAN-22) and a change may start (WLAN-23).
    std::optional<HolsterCue> service(std::uint64_t tick, const HolsterType& type, std::uint32_t ticks_per_second,
                                      const HolsterInputs& inputs) noexcept;

    // The translation the bone takes on top of its animated pose; nullopt without the bone.
    [[nodiscard]] std::optional<HolsterVector> translation() const noexcept;
    [[nodiscard]] HolsterPhase phase() const noexcept;
    [[nodiscard]] bool drawn() const noexcept { return drawn_; }
    // WLAN-25: the unit's engine idle, moving and cinematic loops may not start.
    [[nodiscard]] bool engine_loops_blocked() const noexcept { return engine_loops_blocked_; }

private:
    void move_bone(std::uint64_t tick, const HolsterType& type) noexcept;

    bool bone_{};
    bool drawn_{};
    bool in_flight_{};
    bool engine_loops_blocked_{};
    // The running change's first and last frames; both zero for none.
    std::int64_t start_{};
    std::int64_t end_{};
    std::uint64_t last_wanted_{};
    HolsterVector offset_{};
};

} // namespace eawr::presentation::animation
