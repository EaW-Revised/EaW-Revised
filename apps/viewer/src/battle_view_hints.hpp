#pragma once

// A battle's screen settings in a save: where the camera stands and which units each control-group key holds
// (docs/checkpoint-format.md "Battle view hints", BVS-01..BVS-04). Skirmish and campaign saves share this block inside
// their presentation hints (section 0x8000). They belong to one player's screen: never hashed, never journalled, never
// sent as an order.
//
// Encoding, little-endian. Camera: six IEEE-754 binary32 bit patterns as u32 (render target x, y, z, zoom, yaw and field
// of view in degrees). Control groups: for each of the ten groups, key 0 first, a u32 member count and that many u64
// entity IDs in the order the group recalls them.

#include "eawr/sim/commands.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace eawr::viewer {

struct BattleSaveCamera final {
    std::array<float, 3> target{};
    float zoom{};
    float yaw_degrees{};
    float fov_degrees{}; // CAMIN-FOV-1: the wheel's field of view; 0 keeps the camera's default
    friend bool operator==(const BattleSaveCamera&, const BattleSaveCamera&) = default;
};

using BattleSaveGroups = std::array<std::vector<sim::EntityId>, 10>;

struct BattleSaveView final {
    std::optional<BattleSaveCamera> camera;
    BattleSaveGroups groups{};
    friend bool operator==(const BattleSaveView&, const BattleSaveView&) = default;
};

namespace hint_bytes {

template <typename Value>
void put(std::vector<std::uint8_t>& bytes, const Value value) {
    for (unsigned shift = 0; shift < sizeof(Value) * 8U; shift += 8U) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

template <typename Value>
[[nodiscard]] bool take(const std::vector<std::uint8_t>& bytes, std::size_t& at, Value& value) {
    if (at > bytes.size() || bytes.size() - at < sizeof(Value)) return false;
    value = 0;
    for (unsigned shift = 0; shift < sizeof(Value) * 8U; shift += 8U) value = static_cast<Value>(value | (static_cast<Value>(bytes[at++]) << shift));
    return true;
}

} // namespace hint_bytes

inline void put_battle_camera(std::vector<std::uint8_t>& bytes, const BattleSaveCamera& camera) {
    for (const float value : {camera.target[0], camera.target[1], camera.target[2], camera.zoom, camera.yaw_degrees, camera.fov_degrees})
        hint_bytes::put(bytes, std::bit_cast<std::uint32_t>(value));
}

// `with_fov` is false for the older camera block that kept no field of view.
[[nodiscard]] inline std::optional<BattleSaveCamera> take_battle_camera(const std::vector<std::uint8_t>& bytes, std::size_t& at,
                                                                        const bool with_fov = true) {
    std::array<float, 6> values{};
    for (std::size_t index = 0; index < (with_fov ? 6U : 5U); ++index) {
        std::uint32_t raw{};
        if (!hint_bytes::take(bytes, at, raw)) return std::nullopt;
        values[index] = std::bit_cast<float>(raw);
        if (!std::isfinite(values[index])) return std::nullopt;
    }
    return BattleSaveCamera{{values[0], values[1], values[2]}, values[3], values[4], values[5]};
}

inline void put_battle_groups(std::vector<std::uint8_t>& bytes, const BattleSaveGroups& groups) {
    for (const auto& members : groups) {
        hint_bytes::put(bytes, static_cast<std::uint32_t>(members.size()));
        for (const sim::EntityId member : members) hint_bytes::put(bytes, member);
    }
}

[[nodiscard]] inline bool take_battle_groups(const std::vector<std::uint8_t>& bytes, std::size_t& at, BattleSaveGroups& groups) {
    for (auto& members : groups) {
        std::uint32_t count{};
        if (!hint_bytes::take(bytes, at, count) || count > (bytes.size() - at) / sizeof(sim::EntityId)) return false;
        members.resize(count);
        for (sim::EntityId& member : members)
            if (!hint_bytes::take(bytes, at, member) || member == sim::invalid_entity_id) return false;
    }
    return true;
}

} // namespace eawr::viewer
