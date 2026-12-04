#pragma once

#include "eawr/campaign/conflict.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace eawr::campaign {
// #9283: the orders a seat that stays out of a running child battle may give on the paused galaxy. The galaxy itself stays under its
// system hold; only these orders change it, and only when they touch nothing the unresolved battle can change.
//
// A pure function of the agreed galaxy snapshot and the conflict record, so every peer, the viewer and the authoritative session
// reach the same verdict. Empty: the order may be applied. Otherwise the text names why it is refused (shown to the player).
struct StayoutVerdict {
    bool kind_allowed{};          // the order kind is one of the independent paused-galaxy orders
    std::optional<std::string> refusal; // set when the kind is allowed but the battle locks its targets
};
[[nodiscard]] StayoutVerdict stayout_order_verdict(const sim::galactic::CommandPayload& payload, const ConflictRecord& conflict,
    const sim::galactic::GalacticSnapshot& snapshot, sim::galactic::PlayerId issuer = 0);
// The viewer's questions about one target while a battle runs: is the planet / fleet / unit locked by the battle.
[[nodiscard]] bool stayout_planet_locked(const ConflictRecord& conflict, sim::galactic::PlanetId planet) noexcept;
[[nodiscard]] bool stayout_entity_locked(const ConflictRecord& conflict, const sim::galactic::GalacticSnapshot& snapshot,
    sim::EntityId id) noexcept;
inline constexpr const char* stayout_battle_reason = "refused: a battle is in progress there";
// The treasury of a faction that has a ledger in the battle belongs to the battle until it returns (the ledger lands on the galaxy as it ends).
// A seat of such a faction is bound to the battle, so this holds a seat that is somehow outside it to the same single owner of the money.
inline constexpr const char* stayout_treasury_reason = "refused: your faction's treasury is in the battle";
[[nodiscard]] bool stayout_treasury_locked(const ConflictRecord& conflict, sim::galactic::PlayerId player) noexcept;
} // namespace eawr::campaign
