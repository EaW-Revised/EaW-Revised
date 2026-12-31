#pragma once

#include "galactic_ai_actions.hpp"

namespace eawr::script::foc::galactic_ai::economic_replay {
using Bytes = std::vector<std::uint8_t>;
[[nodiscard]] Bytes production(const gc::GalacticSession::NativeProductionRequest&, const gc::GalacticSession::NativeProductionReceipt&);
[[nodiscard]] Bytes payment(const gc::GalacticSession::NativeProductionNotice&, const gc::GalacticSession::NativeProductionPayment&);
// Both plans and Spawn_Unit report construction to the story. Only plans cancel pending returns.
inline constexpr std::uint64_t magic_announces = std::uint64_t{1} << 63;
inline constexpr std::uint64_t magic_cancels_returns = std::uint64_t{1} << 62;
inline constexpr std::uint64_t magic_count_mask = ~(magic_announces | magic_cancels_returns);
[[nodiscard]] Bytes magic(const ActionRequest&, std::span<const sim::EntityId>, bool announces = false, bool plan_creation = false);
[[nodiscard]] Bytes cash(gc::PlayerId, sim::math::Fixed amount, sim::math::Fixed multiplier, sim::math::Fixed actual);
[[nodiscard]] Bytes finish(sim::EntityId, bool salvage, sim::math::Fixed multiplier);
}
