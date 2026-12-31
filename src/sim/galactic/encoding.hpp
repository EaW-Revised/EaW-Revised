#pragma once

#include "eawr/core/diagnostic.hpp"
#include "eawr/sim/galactic/events.hpp"
#include "eawr/sim/galactic/history.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::sim::galactic { class OfferPool; }

// Canonical little-endian encodings of the galaxy's state sections and snapshot parts. The state
// hash, the snapshot hash and (later) the checkpoint's galaxy sections share them.
namespace eawr::sim::galactic::detail {

inline constexpr std::array<std::uint8_t, 8> state_magic{'E', 'A', 'W', 'R', 'G', 'S', 'T', 0};
inline constexpr std::array<std::uint8_t, 8> snapshot_magic{'E', 'A', 'W', 'R', 'G', 'S', 'N', 0};
inline constexpr std::uint32_t state_encoding_version = 27;
inline constexpr std::uint16_t section_version = 1;

void put_u8(std::vector<std::uint8_t>& bytes, std::uint8_t value);
void put_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value);
void put_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value);
void put_u64(std::vector<std::uint8_t>& bytes, std::uint64_t value);
void put_i64(std::vector<std::uint8_t>& bytes, std::int64_t value);
void put_bytes(std::vector<std::uint8_t>& bytes, std::span<const std::uint8_t> value);
void encode_history(std::vector<std::uint8_t>&, const HistoryArchive&);

void encode_players(std::vector<std::uint8_t>& bytes, std::span<const GalacticPlayer> players);
void encode_player_economy(std::vector<std::uint8_t>& bytes, const PlayerEconomySetup& economy);
void encode_fiscal(std::vector<std::uint8_t>& bytes, const FiscalSetup& fiscal);
// With a pool (the checkpoint form, #9463) the offer basis rows are one u32 index into it; see income_pooled_version.
void encode_income(std::vector<std::uint8_t>&, const IncomeSetup&, OfferPool* pool = nullptr);
void encode_income_state(std::vector<std::uint8_t>&, const IncomeState&, OfferPool* pool = nullptr);
void encode_economy_corruption(std::vector<std::uint8_t>&, const EconomyCorruptionState&);
// 15: the list of types with the generic-hero mark (WGCH-52).
// 16: the absence that a sabotage ability authors itself (WGCH-70/77). A set-up that authors none is still written as 15, and 15
// reads as "not authored".
// 17: 16 with the list of types that keep generic heroes from siphoning (WGCH-39/103) at its end. A set-up without one is written as
// 15 or 16, and those read as "none". In 17 every sabotage ability has its absence, authored or not.
inline constexpr std::uint32_t ability_setup_version = 17;
inline constexpr std::uint32_t sabotage_absence_setup = 16;
inline constexpr std::uint32_t oldest_ability_setup = 15;
void encode_ability_setup(std::vector<std::uint8_t>&, const GalacticAbilitySetup&);
[[nodiscard]] std::optional<GalacticAbilitySetup> decode_ability_setup(std::span<const std::uint8_t>);
void encode_ability_state(std::vector<std::uint8_t>&, const GalacticAbilityState&);
void encode_prepared_ability(std::vector<std::uint8_t>&, const PreparedAbility&);
[[nodiscard]] std::optional<PreparedAbility> decode_prepared_ability(std::span<const std::uint8_t>);
[[nodiscard]] std::optional<EconomyCorruptionState> decode_economy_corruption(std::span<const std::uint8_t>);
// The income setup encoding version (the first payload byte): 3 added each production reduction's optional source owner.
inline constexpr std::uint8_t income_encoding_version = 3;
// The first byte of the pooled form. The replay file and the state hash keep the inline form.
inline constexpr std::uint8_t income_pooled_version = 0x80 | income_encoding_version;
// With a pool only the pooled form reads; without one only the inline form.
[[nodiscard]] std::optional<IncomeSetup> decode_income(std::span<const std::uint8_t>, const OfferPool* pool = nullptr);
void encode_census(std::vector<std::uint8_t>&, const PopulationCensus&);
// The same bytes with the object rows supplied separately, so a caller holding the rows elsewhere does not copy the census.
void encode_census(std::vector<std::uint8_t>&, const PopulationCensus&, std::span<const CensusObject* const> objects);
void encode_population(std::vector<std::uint8_t>&, std::span<const PopulationTotal>);
[[nodiscard]] std::optional<PopulationCensus> decode_census(std::span<const std::uint8_t>);
void encode_production(std::vector<std::uint8_t>& bytes, const ProductionSetup& production);
// Hash domain 8 replaces each immutable offer table with its SHA-256 digest.
// Replay/checkpoint/canonical-state encodings continue to carry the complete tables.
using ProductionOfferDigests = std::vector<std::array<std::uint8_t, 32>>;
[[nodiscard]] ProductionOfferDigests production_offer_digests(const ProductionSetup&);
void encode_production_hash(std::vector<std::uint8_t>&, const ProductionSetup&, const ProductionOfferDigests&);
// The canonical encoding of each planet's immutable offer table (the exact bytes a planet row carries), built once per
// owner and reused by the lockstep exchange encode (#5519). Same immutability contract as the offer digests above.
using ProductionOfferRows = std::vector<std::vector<std::uint8_t>>;
[[nodiscard]] ProductionOfferRows production_offer_rows(const ProductionSetup&);
void encode_production(std::vector<std::uint8_t>& bytes, const ProductionSetup& production, const ProductionOfferRows& offer_rows);
// Mutable admission inputs, excluding offer content and queue payment/countdown fields: the part every producer shares
// (queue bound, the local player's row, fleet blockers) and one producer's own part.
void encode_production_menu_globals(std::vector<std::uint8_t>&, const ProductionSetup&, PlayerId);
void encode_production_menu_planet(std::vector<std::uint8_t>&, const PlanetProduction&);
// Checkpoint form (wire marker 9): each planet's offer table is one u32 index into `pool`, which the caller writes as the
// checkpoint's offer-pool section. decode_production with a pool reads only marker 9; without one, only marker 7.
void encode_production_pooled(std::vector<std::uint8_t>& bytes, const ProductionSetup& production, OfferPool& pool);
[[nodiscard]] std::optional<ProductionSetup> decode_production(std::span<const std::uint8_t> bytes, const OfferPool* pool = nullptr);
// The pool section's payload, split from OfferPool so the row layout stays beside the replay's offer rows.
[[nodiscard]] std::vector<std::uint8_t> encode_offer_pool(const std::vector<ProductionOffer>& offers,
    const std::vector<std::vector<std::uint32_t>>& tables, const std::vector<SharedRows<IncomeSetup::OfferBasis>>& income);
[[nodiscard]] bool decode_offer_pool(std::span<const std::uint8_t> bytes, std::vector<ProductionOffer>& offers,
    std::vector<std::vector<std::uint32_t>>& tables, std::vector<SharedRows<IncomeSetup::OfferBasis>>& income);
[[nodiscard]] std::uint64_t offer_row_hash(const ProductionOffer& offer, std::vector<std::uint8_t>& scratch);
void encode_observer(std::vector<std::uint8_t>&, const ObserverSetup&);
void encode_planet_access(std::vector<std::uint8_t>&, const PlanetAccessState&);
[[nodiscard]] std::optional<PlanetAccessState> decode_planet_access(std::span<const std::uint8_t>);
[[nodiscard]] std::optional<ObserverSetup> decode_observer(std::span<const std::uint8_t>);
void encode_observer_command(std::vector<std::uint8_t>&, const ObserverCommand&);
[[nodiscard]] std::optional<ObserverCommand> decode_observer_command(std::span<const std::uint8_t>);
void encode_planet(std::vector<std::uint8_t>& bytes, const Planet& planet);
void encode_route(std::vector<std::uint8_t>& bytes, const Route& route);
void encode_fleet(std::vector<std::uint8_t>& bytes, const Fleet& fleet);
// Extension/state payload; legacy fleet row encoding is unchanged.
void encode_fleet_control(std::vector<std::uint8_t>& bytes, const FleetControlSetup& control,
    std::span<const Fleet> fleets);
void encode_movement(std::vector<std::uint8_t>& bytes, const MovementSetup& inputs, std::span<const Fleet> fleets);
struct DecodedMovement {
    MovementSetup inputs;
    std::vector<std::pair<FleetId, FleetMotion>> fleets;
};
[[nodiscard]] core::Result<DecodedMovement> decode_movement(std::span<const std::uint8_t> bytes);
void encode_control(std::vector<std::uint8_t>& bytes, const PoliticalControlSetup& inputs);
[[nodiscard]] core::Result<PoliticalControlSetup> decode_control(std::span<const std::uint8_t> bytes);
void encode_event(std::vector<std::uint8_t>& bytes, const GalacticEvent& event);
void encode_seat_control(std::vector<std::uint8_t>& bytes, const SeatControlSetup& control);
void encode_seat_control_state(std::vector<std::uint8_t>& bytes, const SeatControlState& state);

// Raw digest bytes of a lowercase hex SHA-256.
[[nodiscard]] std::array<std::uint8_t, 32> digest_bytes(std::string_view hex) noexcept;

[[nodiscard]] core::Diagnostic diagnostic(std::string_view code, std::string message);

} // namespace eawr::sim::galactic::detail
