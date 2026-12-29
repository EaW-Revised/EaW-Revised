#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <optional>
#include <string>
#include <vector>
#include <span>

namespace eawr::sim { class PartitionExecutor; }

namespace eawr::campaign {

// #10600: the AI identity a held faction's battle keeps for the moment its last human drops. It exists only in the battle's
// controller policy: it is no galaxy or lobby seat, and its ID lies far outside the range those are numbered in.
inline constexpr std::uint32_t battle_fallback_seat_base = 0x40000000U;
[[nodiscard]] constexpr sim::SeatId battle_fallback_seat(const sim::tactical::PlayerId player) noexcept {
    return {battle_fallback_seat_base + static_cast<std::uint32_t>(player)};
}
[[nodiscard]] constexpr bool is_battle_fallback_seat(const sim::SeatId seat) noexcept { return seat.value >= battle_fallback_seat_base; }

// Value records for the boundary in galactic architecture section 3. No health crosses it
// (WGT-24); roster selection, map placement and reconciliation remain their rule owners' work.
enum class BattleLayer { space, land };
enum class ScriptRequirement { required, none }; // none is an explicit synthetic, scriptless owner
enum class ForceRole { deployed, reinforcement, escort, rider, retained, orbital };
struct ConflictForce {
    sim::EntityId id{};
    sim::galactic::TypeId type{};
    sim::galactic::PlayerId owner{};
    sim::EntityId parent{};
    ForceRole role{ForceRole::deployed};
    bool destroy_after_tactical{}, hero{};
    sim::tactical::TypeId tactical_type{}; // zero retains the original type (ADR-017)
    sim::EntityId carrier{}; // spatial carrier for a resolved contained rider
    sim::tactical::TypeId purchase_type{}; // zero retains type; ADR-017 original tactical purchase identity
    friend bool operator==(const ConflictForce&, const ConflictForce&) = default;
};
struct BattleSeat {
    sim::galactic::SeatId seat{};
    sim::tactical::PlayerId player{}; // zero is a read-only observer
    friend bool operator==(const BattleSeat&, const BattleSeat&) = default;
};
struct ReturnedUpgrade {
    sim::tactical::TypeId type{};
    sim::EntityId holder{};
    sim::galactic::PlayerId owner{};
    friend bool operator==(const ReturnedUpgrade&, const ReturnedUpgrade&) = default;
};
struct ConflictRecord {
    sim::EntityId id{};
    BattleLayer layer{BattleLayer::space};
    sim::galactic::PlanetId planet{};
    sim::galactic::PlayerId invader{}, defender{};
    bool raid{}, corruption_mission{}, tutorial{}, ai_tactical_credits{};
    std::vector<ConflictForce> forces; // ascending persistent ID
    std::vector<BattleSeat> seats; // ascending seat ID; effective conflict-scoped assignment
    sim::EntityId station{}, superweapon{};
    sim::galactic::PlayerId station_owner{}; // owner of the planet starbase the station stands for; zero means the defender (WGM-202)
    sim::galactic::TypeId station_type{};
    std::uint32_t station_level{}, terrain_index{};
    std::string map_identity, story_plot;
    std::vector<std::uint8_t> linked_mission_options; // validated by the story owner; WST-U09 gated
    std::vector<std::pair<sim::EntityId, std::uint32_t>> structure_markers; // WGT-12 remembered map record
    std::vector<ReturnedUpgrade> upgrades; // retained planet upgrades supplied to entry preparation
    sim::tactical::TacticalSetup tactical; // resolved placement and victory inputs belong to the entry builder
    std::uint64_t corruption_request{}; // live host request; zero for ordinary conflict
    // WGT-100: facts of the conflict planet read at entry for the tactical superweapon gate: the planet type allows the
    // superweapon to destroy it (Planet_Is_Destroyable_By_TSW), and the planet is already destroyed. False without a conflict.
    bool planet_destroyable_by_tsw{}, planet_destroyed{};
    friend bool operator==(const ConflictRecord&, const ConflictRecord&) = default;
};

// WGM-202: the tactical station fights for its starbase owner when that is a battle side, otherwise for the defender.
[[nodiscard]] sim::galactic::PlayerId station_side(const ConflictRecord& record) noexcept;

// WST-128: a LINK_TACTICAL battle whose option 13 (show the battle-pending dialog, the seventh stored option) is off starts as
// soon as it has loaded; nothing waits for Begin. Every other battle keeps the loading screen's Begin.
[[nodiscard]] inline bool linked_battle_starts_when_loaded(const ConflictRecord& record) noexcept {
    constexpr std::size_t pending_dialog = 6;
    return record.linked_mission_options.size() > pending_dialog && record.linked_mission_options[pending_dialog] == 0;
}

// `despawned` (#8670, WGT-12): an object script removed the unit from the battle (Object.Despawn). The galaxy drops it like a
// destroyed identity, but it is no casualty: no loss row, no scoring death, no final blow. Appended last so older rows keep
// their numbers.
enum class ForceDisposition { survived, destroyed, retreated, destroy_after_tactical, despawned };
struct ForceResult {
    sim::EntityId id{};
    ForceDisposition disposition{ForceDisposition::survived};
    sim::galactic::PlayerId final_blow_player{};
    bool hero_defeated{};
    friend bool operator==(const ForceResult&, const ForceResult&) = default;
};
struct ReturnedCredits {
    sim::galactic::PlayerId player{};
    sim::math::Fixed credits{};
    friend bool operator==(const ReturnedCredits&, const ReturnedCredits&) = default;
};

struct BattleCasualty {
    sim::EntityId id{};
    sim::tactical::TypeId tactical_type{};
    sim::galactic::TypeId original_type{}; // zero for battle-only objects
    sim::galactic::PlayerId owner{}, final_blow_player{};
    friend bool operator==(const BattleCasualty&, const BattleCasualty&) = default;
};
struct InvasionOffer {
    sim::galactic::PlanetId planet{};
    sim::galactic::FleetId fleet{};
    sim::galactic::PlayerId player{};
    std::vector<sim::EntityId> transports; // WGP-88: prepared identity, not visibility permission
    friend bool operator==(const InvasionOffer&, const InvasionOffer&) = default;
};
struct BattleResult {
    sim::EntityId conflict{};
    sim::galactic::PlayerId winner{};
    std::optional<sim::galactic::PlayerId> retreat_player;
    std::vector<ForceResult> forces; // ascending persistent ID, including undeployed reserves
    std::uint32_t station_level{};
    bool superweapon_destroyed{};
    sim::galactic::PlayerId superweapon_killer{};
    // TSW-10: the tactical super weapon destroyed the conflict planet during the battle (the planet_obliterated tick
    // event). The galactic side commits the ruins when it consumes the event; this carries the same fact through the
    // return and the save.
    bool planet_destroyed{};
    std::optional<bool> corruption_success; // unknown until that mission's rule owner supplies it
    std::vector<ReturnedCredits> credits;
    std::vector<ReturnedUpgrade> upgrades;
    std::vector<BattleCasualty> casualties;
    std::vector<InvasionOffer> invasion_offers; // prepared survivors; visible admission is a separate observer fact
    // The salvage each player collected in the battle, ascending player ID. Every peer holds the same rows and shows only its own
    // player's (GHUD-S88); a player without a row has no known tally. Empty unless the producer supplies sourced accounting.
    std::vector<ReturnedCredits> bounties;
    std::uint64_t tactical_frames{};
    // WGM-82/WGT-U04: deliberately empty until the return-side question is settled.
    std::vector<std::uint8_t> reserved_health;
    friend bool operator==(const BattleResult&, const BattleResult&) = default;
};

// WGT-84, WBP-19/27/32: the planet records that one battle step changes. `built` holds the pad children finished in the step, in
// completion order, with the pad's map enable level. `removed` holds the children that were sold or killed, also by the death of
// their pad; one that a script despawned, or whose pad it despawned, was only detached, which removes no record.
struct TacticalBuiltChanges {
    std::vector<sim::galactic::TacticalBuiltStructure> removed, built;
};

// Replaceable deterministic solver seam (WAR-28/51). The model owns its bounded progress and
// checkpoint encoding; GameSession never supplies a wall clock or invents a FoC solver here.
class AutoResolveModel {
public:
    virtual ~AutoResolveModel() = default;
    [[nodiscard]] virtual core::Result<void> begin(const ConflictRecord& conflict) = 0;
    [[nodiscard]] virtual core::Result<std::optional<BattleResult>> step(const sim::PartitionExecutor& executor) = 0;
    [[nodiscard]] virtual std::vector<std::uint8_t> encode_state() const = 0;
    [[nodiscard]] virtual core::Result<void> restore(std::span<const std::uint8_t> state) = 0;
};

// H(session seed, conflict ID), without ambient RNG state.
[[nodiscard]] std::uint64_t child_seed(std::uint64_t session_seed, sim::EntityId conflict);

// WGP-81: a battle that a story link (LINK_TACTICAL, WST-50) or a corruption mission queued ends without the battle-end screen.
// The galaxy goes straight on, and the story hears battle_end_closed at its next service (WST-114).
[[nodiscard]] inline bool battle_end_screen_skipped(const ConflictRecord& record) noexcept {
    return record.corruption_mission || !record.linked_mission_options.empty();
}

} // namespace eawr::campaign
