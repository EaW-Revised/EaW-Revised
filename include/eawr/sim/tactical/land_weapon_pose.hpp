#pragma once

#include "eawr/sim/math/geometry.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace eawr::sim::tactical {

// Only channels on paths from a firing marker to the root are needed for combat.
// All samples cross the binary32 boundary at load time. A constant track has one key.
struct LandWeaponAnimation {
    enum Clip : std::uint8_t {
        idle, move, walk, start, stop1, stop2, stop3, stop4, attack, attack_idle,
        left_begin, left, left_half, left_quarter, left_end, right_begin, right, right_half, right_quarter, right_end, deploy, count
    };
    static constexpr std::uint32_t absent = 0xffffffffU;
    struct Key {
        math::Vec3 translation{}, scale{};
        math::Quat rotation{};
        bool operator==(const Key&) const = default;
    };
    struct Track {
        std::vector<Key> keys;
        bool base{};
        bool operator==(const Track&) const = default;
    };
    struct Sequence {
        std::uint32_t frames{};
        math::Fixed fps{};
        std::vector<Track> tracks;
        bool operator==(const Sequence&) const = default;
    };
    struct Mount {
        std::uint32_t a{absent}, b{absent}, yaw{absent}, pitch{absent};
        // An attached gun turns in its own model before its owner's animation.
        std::uint32_t socket{absent};
        math::Mat3x4 bind{};
        bool operator==(const Mount&) const = default;
    };
    std::vector<std::uint32_t> parents, muzzles;
    std::vector<Mount> mounts;
    std::vector<math::Mat3x4> local_bind; // an overlay may run on a skeleton without an idle clip
    std::uint32_t turret{absent}, barrel{absent};
    math::Mat3x4 root{};
    math::Fixed scale{}, movement_speed{}, walk_speed{}, pivot_speed{}, bank_limit{}, roll_rate{};
    bool overlay{};
    std::array<Sequence, count> clips;
    std::vector<Sequence> further_attacks;
    [[nodiscard]] const Sequence& sequence(std::uint8_t kind, std::uint8_t variant) const noexcept {
        if (kind == attack && variant && variant <= further_attacks.size()) return further_attacks[variant - 1U];
        return clips[kind];
    }
    bool operator==(const LandWeaponAnimation&) const = default;
};

struct LandWeaponRig {
    std::shared_ptr<const LandWeaponAnimation> data;
    bool operator==(const LandWeaponRig& other) const {
        return data == other.data || (data && other.data && *data == *other.data);
    }
};

// The shot reads the pose already playing. Its attack starts on the next service.
struct LandWeaponClock {
    std::uint8_t clip{}, outgoing{}, variant{}, prior_variant{};
    math::Fixed blend_ticks{}, step{}, prior_step{};
    math::Fixed cursor{}, prior{}, blend{}, facing{}, roll{};
    std::uint64_t last_shot{}; // completed tick, zero before the first shot
    std::uint32_t relax_frames{}; // UA-04: refreshed while tracking, counts down after target loss
};

} // namespace eawr::sim::tactical
