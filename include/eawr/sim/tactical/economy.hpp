#pragma once

#include "eawr/core/result.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/sim/tactical/free_space.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/type_flags.hpp"

#include <array>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Skirmish purchasing (#530, docs/behaviour/space-purchasing.md): credits and income (PU-01 to
// PU-07), the station build queues (PU-10 to PU-22) and the hyperspace arrival of bought units
// (PU-30 to PU-39). Everything here is a pure function of Q24 values and integers: no clock,
// thread or host input.
namespace eawr::sim::tactical {

enum class BuildQueue : std::uint8_t {
    units = 0,    // Tactical_Units
    upgrades = 1, // Tactical_Upgrades
};
inline constexpr std::uint32_t build_queue_count = 2;

// What a completed build becomes (PU-19). A unit joins its owner's reinforcement pool; an upgrade
// (a station upgrade or level-up, #540) or a structure (a build-pad object, #541) is recorded for
// its station until the rules that apply it exist.
enum class BuildKind : std::uint8_t {
    unit = 0,
    upgrade = 1,
    structure = 2,
};

// WPR-33: absent limits allow a build; zero explicitly forbids it.
struct BuildRequirements {
    std::optional<std::uint32_t> lifetime_player;
    std::optional<std::uint32_t> current_player;
    std::optional<std::uint32_t> lifetime_allies;
    std::optional<std::uint32_t> current_allies;
    std::vector<TypeId> prerequisites;
    friend bool operator==(const BuildRequirements&, const BuildRequirements&) = default;
};

// WPR-51: percentages, in health, damage, energy, shield, defense, speed order, then the hardpoint
// fire range (WFR-01: the debug build's fire-range modifier list, uncapped).
using CombatBonuses = std::array<math::Fixed, 7>;
struct UpgradeBonus {
    std::uint32_t stacking_category{};
    std::vector<TypeId> applicable;
    CombatBonuses percentages{};
    math::Fixed ability_recharge{}; // WAB-11, sampled only at land recharge starts
    friend bool operator==(const UpgradeBonus&, const UpgradeBonus&) = default;
};
// WHE-13..19/53: immutable, prequalified type lists; the source owns its recipient ledger.
struct CommandBonusProfile {
    TypeId type{};
    std::uint32_t slot{};
    UpgradeBonus bonus;
    FactionId specific_faction{};
    bool battlefield{}, all_allies{}; // WGT-50: player ledger, not a recipient-type filter
    math::Fixed reveal_delta{};
    std::vector<PlayerId> enabled_players; // WGT-49: explicit locks override authored default
    bool apply_to_self{}; // WHE-53: the debug build's creation flag defaults off
    bool retreat_prevention{}; // WRP-02: bearer player's retreat gate
    // Last, so positional initializers of the earlier fields stay valid.
    math::Fixed stealth_delta{}, capture_delta{}; // WBR-02: (multiplier - 1) player ledger entries
    bool special_weapons{}; // WBR-03: an Enable_Special_Weapons source
    math::Fixed deploy_delta{}; // LR5-10: held land unload-wait modifier (multiplier - 1)
    bool base_shield_upgrade{}; // LBS-01: held land base shield card
    // WBR-05: the authored ability name in lower case, the key a hardpoint lock or an Enable_Ability upgrade switches it by.
    // Empty (campaign, land and held rows) is always on.
    std::string ability_name{};
    bool initially_enabled{true};
    bool reverse{}; // WBR-04: the entries belong to the time after the ability ended
    bool spares_landed_squads{}; // LR5-23: the holder's unloaded squads get no landing vulnerability
    friend bool operator==(const CommandBonusProfile&, const CommandBonusProfile&) = default;
};
struct IncomeModifier {
    TypeId target_source{};
    std::uint32_t stacking_category{};
    math::Fixed percentage{};
    math::Fixed additive{};
    math::Fixed interval_percentage{};
    bool all_allies{};
    bool reverse{};
    std::string name{};
    bool initially_enabled{true};
    bool automatic{true};
    friend bool operator==(const IncomeModifier&, const IncomeModifier&) = default;
};

// WST-03: one cloak-duration contribution, (Stealth_Duration_Multiplier - 1), to its holder's owner
// (and, with all_allies, the owner's allies). Category maximum, categories summed.
struct StealthDurationModifier {
    std::uint32_t stacking_category{};
    math::Fixed percentage{};
    bool all_allies{};
    friend bool operator==(const StealthDurationModifier&, const StealthDurationModifier&) = default;
};

// WRB-05: Enable_Ability on an upgrade object: the nested ability (by its authored name, lower case)
// it switches on for the listed types, for its holder and, when `all_allies`, the holder's allies.
struct AbilityEnableRule {
    std::string ability_name;
    std::vector<TypeId> applicable; // sorted, unique
    bool all_allies{};
    friend bool operator==(const AbilityEnableRule&, const AbilityEnableRule&) = default;
};

struct UpgradeProfile {
    struct Bounty {
        math::Fixed percentage{};
        std::int32_t category{};
        std::vector<FactionId> factions{};
        bool all_allies{};
        friend bool operator==(const Bounty&, const Bounty&) = default;
    };
    TypeId type{};
    bool level_up{};
    bool increments_tech{};
    TypeId removes_previous{};
    std::vector<UpgradeBonus> bonuses;
    std::vector<IncomeModifier> income_modifiers{};
    std::vector<StealthDurationModifier> stealth_duration{};
    std::vector<AbilityEnableRule> ability_enables{}; // WRB-05
    // WSL-49: types added to the holder's free-garrison replacement list, in authored order with repeats. With
    // all_allies they are added once per player allied with the holder, the holder included.
    struct GarrisonAddition {
        std::vector<TypeId> units;
        bool all_allies{};
        friend bool operator==(const GarrisonAddition&, const GarrisonAddition&) = default;
    };
    std::vector<GarrisonAddition> garrison{};
    struct SpecialUnlock {
        bool all_allies{}, reverse{};
        friend bool operator==(const SpecialUnlock&, const SpecialUnlock&) = default;
    };
    std::vector<SpecialUnlock> special_unlocks{};
    bool consume_after_special_fire{};
    std::vector<Bounty> bounties{};
    // LC-68: a held card's Enable_Planetary_Bombardment term, for its owner or (all_allies) each ally of the owner.
    bool bombard_term{}, bombard_all_allies{};
    bool consume_after_bombard{}; // LC-68: removed from its owner when that player's bombardment ends
    bool weatherproof{}; // WLEN-21: the owner's units ignore the land weather
    bool loss_lowers_tech{}; // WPR-87: its destruction costs its owner one tech level
    // LC-61: a held card's Enable_Bombing_Runs term, for its owner or (all_allies) each ally of the owner.
    bool bombing_term{}, bombing_all_allies{};
    bool consume_after_bombing{}; // LC-61: removed from its owner when that player's bombing run ends
    // SSU-03: a station purchase supplies this effect. Direct creation of the same type has no station.
    bool purchase_only_bounties{};
    [[nodiscard]] bool script_creatable() const noexcept {
        return !level_up && (bounties.empty() || purchase_only_bounties);
    }
    friend bool operator==(const UpgradeProfile&, const UpgradeProfile&) = default;
};

// One entry of a station's build list (PU-10 to PU-13, PU-21).
struct BuildOption {
    TypeId type{};
    BuildKind kind{BuildKind::unit};
    BuildQueue queue{BuildQueue::units};
    math::Fixed price{};             // PU-12, whole credits
    std::uint32_t build_frames{};    // PU-13, a human player's
    std::uint32_t ai_build_frames{}; // PU-13 with the AI difficulty's multiplier
    std::uint32_t population{};      // PU-21 Population_Value
    bool available{};                // PU-20: false for an entry M2 shows but never builds
    BuildRequirements requirements{};
    std::string disabled_reason{};    // RG-04: content metadata, outside ledger bytes
    std::vector<TypeId> higher_upgrades{}; // WPR-63: presentation-only successor closure
    friend bool operator==(const BuildOption&, const BuildOption&) = default;
};

// A station type's build list for one faction (PU-10), in list order. A station that levels up
// changes type, and so its menu (#540); nothing here is per faction or per level.
struct StationMenu {
    TypeId station{};
    FactionId faction{};
    std::vector<BuildOption> options;
    TypeId next_level{}; // WPR-52: Next_Level_Base
    bool station_producer{true}; // PU-11: pad menus cannot use the station queue route
    [[nodiscard]] const BuildOption* find(TypeId type) const noexcept;
    friend bool operator==(const StationMenu&, const StationMenu&) = default;
};

inline constexpr std::uint32_t always_on = 0xffffffffU;

// A bonus to an income stream (PU-04): what each recipient gains per frame on top, while the
// hardpoint with index `hardpoint` of the source's HardPoints stands (always_on: always).
struct IncomeBonus {
    math::Fixed per_frame{};
    std::uint32_t hardpoint{always_on};
    std::string name{};
    bool initially_enabled{true};
    bool automatic{true};
    friend bool operator==(const IncomeBonus&, const IncomeBonus&) = default;
};

// A type whose live units pay an income stream (PU-02 to PU-05): the station's, and later a
// mining facility's (#541). Each recipient gains the base plus the standing bonuses per frame;
// a player's income is the sum over every live source it receives from.
struct IncomeProfile {
    TypeId source{};
    math::Fixed per_frame{};
    std::vector<IncomeBonus> bonuses;
    bool split_with_allies{true};
    bool full_amount_to_everyone{true};
    math::Fixed base_value{};       // WBP-44: authored value before modifiers
    math::Fixed interval_seconds{};
    std::string name{};
    bool initially_enabled{true};
    bool automatic{true};
    bool split_favors_owner{};
    math::Fixed owner_income_percentage{};
    // Not none: the stream pays only after its trigger (WIS-01..03); the source is not an earner until then.
    IncomeEventStyle event_style{IncomeEventStyle::none};
    friend bool operator==(const IncomeProfile&, const IncomeProfile&) = default;
};

// WIS-01..03: whether an event starts an event-styled stream. The trigger must be the stream's own style, and the
// stream's handler refuses any request that carries a target object, whatever the style: a Special_Attack
// command with a target, or a Take_Damage hit that has a damage-source object, starts nothing.
[[nodiscard]] inline bool income_event_admits(const IncomeProfile& stream, const IncomeEventStyle trigger,
    const bool has_target_object) noexcept {
    return trigger != IncomeEventStyle::none && stream.event_style == trigger && !has_target_object;
}

// WBP-44: absence is distinct from zero, so a category containing only negative
// contributions retains its greatest signed value. Neutral contributions do not register.
struct IncomeCategory {
    std::uint32_t category{};
    std::array<std::optional<math::Fixed>, 3> winners{};
};

void reduce_income_modifier(const IncomeModifier& modifier, std::span<IncomeCategory> categories);
[[nodiscard]] core::Result<math::Fixed> modified_income_per_frame(math::Fixed base_value,
    math::Fixed base_interval, std::span<const IncomeCategory> categories);

// WBP-30/31: only types with tactical-sale behavior enter this table.
struct PadSaleProfile {
    TypeId type{};
    math::Fixed percentage{math::Fixed::from_raw(math::Fixed::scale / 2)};
    friend bool operator==(const PadSaleProfile&, const PadSaleProfile&) = default;
};

// WTA-45: an AI player's production time under its difficulty's Space_Build_Time_Multiplier. A queue entry's
// ticks round to nearest (PU-13) and stay at least 1; a pad's whole seconds truncate (WBP-15). A multiplier of
// 1 returns the authored value unchanged.
[[nodiscard]] std::uint32_t scaled_ai_frames(std::uint32_t frames, math::Fixed multiplier) noexcept;
[[nodiscard]] std::uint32_t scaled_ai_seconds(std::uint32_t seconds, math::Fixed multiplier) noexcept;

// A lobby player's economy (PU-01, PU-14, PU-18, PU-21, PU-34).
struct EconomyPlayer {
    PlayerId player{};
    math::Fixed credits{};           // starting credits
    std::uint32_t population_cap{};  // Space_Tactical_Unit_Cap of its faction
    bool ai{};                       // no queue limit; refunded when an entry fails (PU-18)
    math::Fixed reinforcement_yaw{}; // degrees: the facing its reinforcements arrive with (PU-34)
    std::uint32_t start_tech{};       // WPR-02
    std::uint32_t max_tech{};
    math::Fixed credit_multiplier{math::Fixed::from_raw(math::Fixed::scale)}; // WPR-12: positive AI changes only
    // WTA-45: the AI difficulty's Space_Build_Time_Multiplier on this AI player's production time; 1 is Normal.
    math::Fixed ai_build_time_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    std::optional<math::Fixed> credit_cap{}; // WGT-27: absent in skirmish
    std::optional<math::Fixed> strategic_credits{}; // WGA-53/54: retained AI balance
    bool tutorial{}; // WST-146: the galaxy's tutorial player builds every queued item in 5 s
    friend constexpr bool operator==(const EconomyPlayer&, const EconomyPlayer&) noexcept = default;
};

// A type whose non-allied units keep reinforcements out of a planar circle (PU-31).
struct PreventionProfile {
    TypeId type{};
    math::Fixed radius{};
    friend constexpr bool operator==(const PreventionProfile&, const PreventionProfile&) noexcept = default;
};

// WR-22/23: shared by authoritative placement and its type-less deployment overlay.
[[nodiscard]] bool reinforcement_prevention_blocks(const math::Vec3& centre,
    math::Fixed radius, const math::Vec3& point) noexcept;
[[nodiscard]] bool reinforcement_inside_bounds(const std::optional<std::array<math::Fixed, 4>>& bounds,
    const math::Vec3& point) noexcept;

// A type's footprint for a bought unit's arrival: its placement box (space-movement PL-02) and its
// height (LZ-01). The arrival's free-space search blocks on every live unit that has a box (PL-08).
struct FootprintProfile {
    TypeId type{};
    std::optional<PlacementBox> box; // none: created on the point and never blocking (PL-02)
    math::Fixed layer_z{};           // Layer_Z_Adjust: a created unit is raised by it (LZ-01), 0 when none
    friend constexpr bool operator==(const FootprintProfile&, const FootprintProfile&) noexcept = default;
};

// The economy content of a skirmish. Like the other content tables it is neither replay data nor
// state; a session without it (empty()) has no economy and hashes exactly as before #530.
struct HeroDeployment {
    TypeId purchase{}, deployed{};
    struct Rider {
        TypeId type{};
        bool named{}, generic{};
        friend bool operator==(const Rider&, const Rider&) = default;
    };
    std::vector<Rider> riders; // WHE-49: authored order, hero members only
    friend bool operator==(const HeroDeployment&, const HeroDeployment&) = default;
};

// Diagnostic-only metadata: intentionally equal regardless of notes/provenance.
struct EconomyLoadNotes {
    std::vector<core::LoadNote> pending;
    std::map<TypeId, std::string> type_names;
    friend bool operator==(const EconomyLoadNotes&, const EconomyLoadNotes&) { return true; }
};

struct EconomyRules {
    EconomyLoadNotes load_notes; // excluded from state, digest, replay and checkpoint encoding
    bool campaign{}; // WGT-26/28: identity reserves, campaign costs and restrictions
    SkirmishMatchPolicy match_policy{};        // replay binding, not a ledger field
    PadRules pads;                            // WBP-01..19: object services, never producer queues
    std::vector<EconomyPlayer> players;        // strictly increasing player ID
    std::vector<StationMenu> menus;            // strictly increasing (station, faction)
    std::vector<IncomeProfile> income;         // strictly increasing source type
    std::vector<PreventionProfile> prevention; // strictly increasing type
    std::vector<FootprintProfile> footprints;  // strictly increasing type: every unit and map object type
    // SSU-13: a unit type's placement box before Scale_Factor, what a Spawn_Unit search tests for the object it places
    // (a type without one searches with its footprint box). Strictly increasing type.
    std::vector<std::pair<TypeId, PlacementBox>> model_boxes;
    std::vector<HeroDeployment> heroes; // WHE-49: strictly increasing purchase type
    std::vector<std::pair<TypeId, std::uint32_t>> campaign_population; // WGT-19/28; no ship menu needed
    // TL-20: each faction's Space_Tactical_Unit_Cap, sorted by faction: the cap an obeying script reinforcement of a side
    // without an account waits on. Bound from the faction data like campaign_population, never recorded.
    std::vector<std::pair<FactionId, std::uint32_t>> faction_space_caps;
    // TL-22: each faction's Space_Retreat_Flight_Move_Increment, sorted by faction: how far its departing unit flies a frame.
    std::vector<std::pair<FactionId, math::Fixed>> faction_flight_steps;
    std::vector<FactionId> campaign_playable_factions; // WGT-116: includes background allies without a command seat
    TypeFlags disabled_types;                 // RG-04: indexed flags, sorted IDs for validation
    std::uint32_t max_queue{5};                // PU-14: human queue limit; 0 denies human purchases
    // PU-06: the share of the income difference to the leading group that the two other groups get. The binding leaves it zero
    // in a battle with fewer than three teams and in every campaign battle.
    math::Fixed losing_team_bonus{};
    // PU-06: the types with the ground-structure role, strictly ascending. Their loss is what beats a land group. Bound only with
    // the bonus, so a battle that cannot pay it never marks anybody.
    std::vector<TypeId> ground_structures{};
    math::Fixed population_allow_fraction{};   // WR-04: Allow_Reinforcement_Percentage_Normalized, in [0, 1]
    bool pay_as_you_go{};                      // PU-15: GameConstants Pay_As_You_Go; bills a human's front entry as it builds
    // PU-31: the playable bounds in the plane, when the map declares them.
    std::optional<std::array<math::Fixed, 4>> bounds; // min x, min y, max x, max y
    // The defense modifier of a unit that just arrived and its duration in frames: the Space_ pair in space (PU-38, FoC -3
    // for 150), the plain pair on land (LR5-22, FoC -2 for 90).
    math::Fixed vulnerability{};
    std::uint32_t vulnerability_frames{};
    math::Fixed collision_distance{};          // WR-25: Space_Reinforcement_Collision_Check_Distance
    std::vector<UpgradeProfile> upgrades; // WPR-22, WPR-51, WPR-52, increasing type
    std::vector<CommandBonusProfile> command_bonuses; // WHE-53: sorted (type, declared slot)
    std::vector<PadSaleProfile> pad_sales; // increasing completed type
    std::vector<std::pair<TypeId, math::Fixed>> bounty_values{}; // WGCH-65: current type, selected mode
    bool bounty_collection_enabled{true};
    // Optional fixture/controller boundary, in completed ticks. Rules stay immutable;
    // economic commits use the effective human/AI policy for their current tick.
    std::map<PlayerId, std::uint64_t> player_ai_start_ticks{};
    [[nodiscard]] bool empty() const noexcept { return players.empty(); }
    [[nodiscard]] const EconomyPlayer* player(PlayerId id) const noexcept;
    [[nodiscard]] std::optional<EconomyPlayer> player_at(PlayerId id, std::uint64_t tick) const noexcept;
    [[nodiscard]] const StationMenu* menu(TypeId station, FactionId faction) const noexcept;
    // WPR-22/33: the menu a producer offers a buyer. An ordinary producer lists its owner's faction group
    // (the purchase gate's rule, also for an allied buyer); a construction pad lists the builder's.
    [[nodiscard]] const StationMenu* producer_menu(TypeId producer, FactionId owner_faction, FactionId buyer_faction) const noexcept;
    [[nodiscard]] const IncomeProfile* stream(TypeId source) const noexcept;
    // The stream a source pays from its creation: an event-styled stream joins the earners when triggered.
    [[nodiscard]] const IncomeProfile* earner_stream(TypeId source) const noexcept;
    [[nodiscard]] const PadSaleProfile* pad_sale(TypeId type) const noexcept;
    [[nodiscard]] const PreventionProfile* prevention_of(TypeId type) const noexcept;
    [[nodiscard]] const FootprintProfile* footprint_of(TypeId type) const noexcept;
    [[nodiscard]] const PlacementBox* model_box_of(TypeId type) const noexcept;
    [[nodiscard]] const HeroDeployment* hero(TypeId purchase) const noexcept {
        const auto found = std::lower_bound(heroes.begin(), heroes.end(), purchase,
            [](const HeroDeployment& entry, const TypeId type) { return entry.purchase < type; });
        return found != heroes.end() && found->purchase == purchase ? &*found : nullptr;
    }
    [[nodiscard]] const UpgradeProfile* upgrade(TypeId type) const noexcept;
    [[nodiscard]] const CommandBonusProfile* capture_upgrade(TypeId type) const noexcept;
    // LR5-10/23: a held upgrade whose whole effect is the land unload wait, the landing vulnerability of squads, or both.
    [[nodiscard]] const CommandBonusProfile* deploy_upgrade(TypeId type) const noexcept;
    // LBS-01: a held upgrade whose whole effect is the upgraded base shield.
    [[nodiscard]] const CommandBonusProfile* base_shield_upgrade(TypeId type) const noexcept;
    // WBR-01, WST-03: a held upgrade whose whole effect is its player's reveal range.
    [[nodiscard]] const CommandBonusProfile* reveal_upgrade(TypeId type) const noexcept;
    friend bool operator==(const EconomyRules&, const EconomyRules&) = default;
};

// Fails with EAWR-SIM-0305 unless every economy player is a declared player, the lists are
// strictly increasing, credits, amounts and radii are nonnegative and bounded, every available
// option has a positive price and build time, and the bounds are ordered.
[[nodiscard]] std::vector<IncomeCategory> initial_income_categories(const EconomyRules& rules, std::size_t partitions);

namespace economy_load {
[[nodiscard]] std::string decimal(math::Fixed value);
void append(core::LoadNoteBuffer& notes, const char* code, const std::string& object, const std::string& tag,
    std::string authored, std::string effective, const std::string& message,
    core::LoadAction action = core::LoadAction::clamped, bool retail_default = false,
    std::string_view diagnostic_code = diagnostic_codes::invalid_setup);
} // namespace economy_load

void normalize_economy(EconomyRules& rules, core::LoadNoteBuffer& notes);
[[nodiscard]] core::Result<EconomyRules> prepare_economy(
    const EconomyRules& source, std::span<const Player> players, core::LoadNoteBuffer& notes);
[[nodiscard]] core::Result<void> validate_economy(const EconomyRules& rules, std::span<const Player> players);

// --- State ---------------------------------------------------------------------------------------

// A queued build (PU-14 to PU-18): the price paid and the frames it takes; the front entry also
// holds the frame it completes in, every other entry zero.
struct QueueEntry {
    TypeId type{};
    EntityId station{};
    math::Fixed paid{};
    std::uint32_t frames{};
    std::uint64_t complete_frame{};
    std::uint64_t entry_id{}; // PU-17: stable across queue shifts, never reused within a player's session.
    SeatId controller_seat{}; // ADR-020: accepted buyer, retained through delayed output.
    friend constexpr bool operator==(const QueueEntry&, const QueueEntry&) noexcept = default;
};

// A completed upgrade or structure and the station that built it (PU-19; #540, #541).
struct IncomeModifierState {
    bool initialized{};
    std::uint64_t next_scan_frame{};
    std::vector<EntityId> attached;
    friend bool operator==(const IncomeModifierState&, const IncomeModifierState&) = default;
};

struct CompletedBuild {
    TypeId type{};
    EntityId station{};
    EntityId object{}; // WPR-22: hidden upgrade object held by its station, stable ID
    std::vector<IncomeModifierState> income_modifiers{};
    std::optional<std::uint64_t> level_up_service_frame{}; // WSL-31: initialized at held-object creation
    std::uint64_t script_identity{}; // SSU-03: direct creation, independent of a station holder
    math::Vec3 script_position{};
    friend constexpr bool operator==(const CompletedBuild&, const CompletedBuild&) noexcept = default;
};

// A player's economy state: credits, the two queues (BuildQueue order), the reinforcement pool
// of completed units in completion order (PU-30) and the completed upgrades and structures.
struct PlayerEconomy {
    PlayerId player{};
    math::Fixed credits{};
    std::array<std::vector<QueueEntry>, build_queue_count> queues;
    std::vector<TypeId> pool;
    std::vector<CompletedBuild> completed;
    // WBP-45/46: reverse termination applies its effects, without periodic service.
    // Retired sources do not count as owned objects or satisfy production prerequisites.
    std::vector<CompletedBuild> income_residuals{};
    // PU-71: presentation metadata, deliberately excluded from canonical ledger bytes.
    std::uint64_t pool_version{};
    std::uint64_t pool_additions{};
    std::uint64_t pool_addition_frame{};
    std::map<TypeId, std::uint64_t> lifetime; // WPR-22 step 1
    std::uint32_t tech_level{};
    // SAE-11: completion-order identities, independent of the logical purchase type.
    std::vector<std::uint64_t> pool_tokens{};
    std::uint64_t next_pool_token{1};
    std::uint64_t next_queue_entry_id{1};
    math::Fixed campaign_extra_releases{}; // WGA-54: authoritative credit bridge
    math::Fixed collected_bounty{}; // WGCH-65: rounded payments, independent of credit cap
    std::map<std::uint64_t, SeatId> pool_controllers{}; // ADR-020: generated output, keyed by stable pool token.
    friend bool operator==(const PlayerEconomy&, const PlayerEconomy&) = default;
};

struct ProductionCounts {
    std::uint64_t owned_player{};
    std::uint64_t current_player{};
    std::uint64_t lifetime_player{};
    std::uint64_t current_allies{};
    std::uint64_t lifetime_allies{};
    std::uint64_t queued_player{}; // WPR-61: query metadata, outside state/hash
    std::uint64_t queued_allies{};
    std::uint64_t owned_allies{}; // SAE-12: live/held allied ownership, excluding queues and pools; query metadata.
};
// WPR-33: counts include queued entries; buying counts one more, a validity sweep does not.
template <typename Counts>
[[nodiscard]] bool production_allowed(const BuildOption& option, const bool buying, Counts&& counts) {
    const auto count = counts(option.type);
    const auto within = [buying](const std::optional<std::uint32_t>& limit, const std::uint64_t value) {
        return !limit || (*limit != 0 && (buying ? value < *limit : value <= *limit));
    };
    const auto& r = option.requirements;
    const auto lifetime_allows = [](const std::optional<std::uint32_t>& limit, const std::uint64_t built) {
        return !limit || built < *limit;
    };
    if (!option.available || !lifetime_allows(r.lifetime_player, count.lifetime_player)
        || !within(r.current_player, count.current_player) || !lifetime_allows(r.lifetime_allies, count.lifetime_allies)
        || !within(r.current_allies, count.current_allies)) return false;
    // WPR-33: allied live/held and pooled objects satisfy prerequisites; queued ones do not.
    for (const auto type : r.prerequisites) {
        const auto prerequisite = counts(type);
        if (prerequisite.current_allies <= prerequisite.queued_allies) return false;
    }
    return true;
}

// WPR-22 removes the previous object, reopening its current-count limit.
// Check the held replacement itself in either staged ledgers or published
// economy views. A WPR-63 menu link alone does not replace an object.
[[nodiscard]] bool redundant_land_research(const EconomyRules& economy, const auto& ledgers,
    const TypeId type, const PlayerId issuer, const PlayerId producer, const auto& allied) {
    const auto* profile = economy.upgrade(type);
    if (!profile) return false;
    const auto* wanted = profile->income_modifiers.size() == 1 ? &profile->income_modifiers.front() : nullptr;
    if (wanted && !wanted->all_allies && producer != issuer) return true;
    for (const auto& account : ledgers) {
        if (!allied(issuer, account.player)) continue;
        for (const auto& held : account.completed) {
            const auto* active = economy.upgrade(held.type);
            if (!active) continue;
            if (active->removes_previous == type) return true;
            if (!wanted) continue;
            // WBP-44 also covers an equivalent yield under a different name.
            for (const auto& effect : active->income_modifiers) {
                if (!effect.all_allies && (wanted->all_allies || issuer != account.player)) continue;
                if (effect.target_source == wanted->target_source && !effect.reverse
                    && effect.stacking_category == wanted->stacking_category
                    && effect.percentage >= wanted->percentage) return true;
            }
        }
    }
    return false;
}

// PU-15: queues `option` at `station` for `player` at `frame` and pays its price. A human under
// pay-as-you-go pays nothing here and needs no credits: service_production bills the front entry.
// Returns the reason it was refused (queue full for a human, too few credits), or none.
[[nodiscard]] RejectReason queue_build(PlayerEconomy& state, const EconomyPlayer& player, const EconomyRules& rules,
    const BuildOption& option, EntityId station, std::uint64_t frame, bool prepaid = false);

// WPR-12: positive AI changes scale by difficulty; debits floor at zero. Skirmish is uncapped.
[[nodiscard]] core::Result<void> change_credits(PlayerEconomy& state, const EconomyPlayer& player, math::Fixed amount);
// PU-06: one account in the losing-team bonus of a frame: its present team, what the income streams paid it, whether it is
// beaten (land only: it and its allies lost their last ground structure), whether an ally's star base or its own stands, and the credits it gets on top.
struct TeamIncome {
    PlayerId player{};
    TeamId team{};
    math::Fixed income{};
    bool beaten{};
    bool starbase{};
    math::Fixed bonus{};
};
// PU-06, WBF-23: fills in `bonus`. The accounts form groups by alliance, and there must be exactly three: the first player's,
// the one of the first player outside it, and everybody else, who must be allied. The group with the highest income gets
// nothing. Each other group has a bonus of its own, (highest income - its income) x `rate`. A player alone in its group gets
// all of it. Several members each get (1 - own share of the group's income) x bonus, which adds up to more than the bonus for
// three or more; a group without income shares in equal parts. A beaten player counts in the totals and shares, but its part is
// paid to nobody. With `needs_starbase` (space) a group is paid only while its first player has an allied star base, its own
// included. The result does not depend on the order of `accounts`.
[[nodiscard]] core::Result<void> share_losing_team_bonus(std::span<TeamIncome> accounts, math::Fixed rate, bool needs_starbase);
// PU-15: the part of `price` due once `built` of `frames` frames are done; all of it at `frames`.
[[nodiscard]] math::Fixed production_share(math::Fixed price, std::uint32_t built, std::uint32_t frames) noexcept;
// PU-17: removes entry `index` of `queue` at `frame` and refunds it: a human gets back what the
// entry has paid, an AI player the built share of the price. The next entry becomes the front when
// the front was removed. False when there is no such entry.
[[nodiscard]] core::Result<bool> cancel_build(PlayerEconomy& state, const EconomyPlayer& player, BuildQueue queue, std::uint32_t index, std::uint64_t frame);
// PU-17, PU-63, WPR-31: a stale identity is refused, without falling back to its former slot.
[[nodiscard]] core::Result<bool> cancel_build_entry(PlayerEconomy& state, const EconomyPlayer& player, BuildQueue queue, std::uint64_t entry_id, std::uint64_t frame);

// PU-18: an AI player's refund for the entry at `index`: the share of its price built by the last
// service before `frame`. Only the front entry ever builds.
[[nodiscard]] math::Fixed built_share(const QueueEntry& entry, std::size_t index, std::uint64_t frame) noexcept;

// No entry is billed while it builds: every price was paid when it was queued.
struct PaidWhenQueued {
    [[nodiscard]] std::optional<math::Fixed> operator()(const QueueEntry&) const noexcept { return std::nullopt; }
};

// PU-18, PU-15, PU-16: one frame's service of both queues. `producible` says whether an entry can
// still be produced; one that cannot is removed (an AI player gets the built share back, a human
// nothing). `billed` gives the full price of an entry paid as it builds: the front pays each
// frame's share and stands still for a frame its owner cannot pay. `kind` says what an entry's
// type is: a completed unit joins the pool, anything else the completed list, in queue order.
template <typename Producible, typename Kind, typename Complete, typename Billed = PaidWhenQueued>
core::Result<void> service_production(PlayerEconomy& state, const EconomyPlayer& player, const std::uint64_t frame,
    Producible&& producible, Kind&& kind, Complete&& complete, Billed&& billed = Billed{}) {
    for (auto& queue : state.queues) {
        for (std::size_t index = queue.size(); index-- > 0;) {
            if (producible(queue[index])) continue;
            if (player.ai) {
                const auto refunded = change_credits(state, player, built_share(queue[index], index, frame));
                if (!refunded) return refunded;
            }
            const bool front = index == 0;
            queue.erase(queue.begin() + static_cast<std::ptrdiff_t>(index));
            if (front && !queue.empty()) queue.front().complete_frame = frame + queue.front().frames;
        }
        if (queue.empty()) continue;
        if (const auto price = billed(queue.front())) {
            auto& front = queue.front();
            const auto left = front.complete_frame > frame ? front.complete_frame - frame : 0U;
            const auto built = front.frames - static_cast<std::uint32_t>(std::min<std::uint64_t>(left, front.frames));
            const auto due = math::Fixed::from_raw(production_share(*price, built, front.frames).raw() - front.paid.raw());
            if (due.raw() > 0) {
                if (state.credits < due) {
                    ++front.complete_frame;
                    continue;
                }
                state.credits = math::Fixed::from_raw(state.credits.raw() - due.raw());
                front.paid = math::Fixed::from_raw(front.paid.raw() + due.raw());
            }
        }
        if (frame < queue.front().complete_frame) continue;
        ++state.lifetime[queue.front().type]; // WPR-22, before creating the completed object
        if (kind(queue.front()) == BuildKind::unit) {
            state.pool.push_back(queue.front().type);
            state.pool_tokens.push_back(state.next_pool_token++);
            ++state.pool_version;
            ++state.pool_additions;
            state.pool_addition_frame = frame;
        } else {
            state.completed.push_back(CompletedBuild{queue.front().type, queue.front().station});
        }
        complete(queue.front());
        queue.erase(queue.begin());
        if (!queue.empty()) queue.front().complete_frame = frame + queue.front().frames;
    }
    return core::Result<void>::success();
}

template <typename Producible, typename Kind>
core::Result<void> service_production(PlayerEconomy& state, const EconomyPlayer& player, const std::uint64_t frame,
    Producible&& producible, Kind&& kind) {
    return service_production(state, player, frame, producible, kind, [](const QueueEntry&) {});
}

// PU-21: population shares are counted in units of 1/population_share_scale, so a squadron's
// craft of up to 16 members share their squadron's value exactly.
inline constexpr std::int64_t population_share_scale = 720720;
// A larger squadron's shares are truncated, so their sum falls short of the exact value by less than one unit a craft.
// A sum this close below a whole number counts as that number.
inline constexpr std::int64_t population_share_slack = 1024;
// WR-04, WPR-41: the count of a sum of shares: its whole part, and one more when the fraction exceeds `allow_fraction`.
[[nodiscard]] std::uint32_t population_count(std::int64_t shares, math::Fixed allow_fraction = {}) noexcept;
// One craft's share of a squadron of `members` craft whose type counts `population`, truncated.
[[nodiscard]] std::int64_t population_share(std::uint32_t population, std::uint32_t members) noexcept;

// --- Arrival (PU-34 to PU-39) --------------------------------------------------------------------

inline constexpr std::uint32_t arrival_frames = 150;        // PU-35: frame 150 ends it
inline constexpr std::uint32_t arrival_visible_frame = 35;  // PU-36, PU-37
inline constexpr std::uint32_t opening_arrival_visible_frame = 30; // OA-06: the first frame within 7000 units of the exit
inline constexpr std::uint32_t arrival_reveal_frame = 120;  // WR-39, debug build
inline constexpr std::uint32_t arrival_sweep_frames = 115;  // WR-25, debug build

// An arriving unit: the arrival frames it has flown (0 in the frame it was created), the point it
// arrives at and its unit facing in the plane.
struct ArrivalState {
    std::uint32_t frame{};
    math::Vec3 exit{};
    math::Vec3 direction{};
    // #9461 TL-16: a Lua Cinematic_Hyperspace_In started this lane (not a reinforcement or opening arrival). Presentation only:
    // the viewer's WR-37 light fade is for reinforcement arrivals. Checkpointed so a loaded session draws alike, NOT in the
    // canonical state bytes (nothing the simulation reads depends on it), so replay and state hashes are unchanged.
    bool scripted{};
    // OA-01..07: the campaign attacker's battle-opening arrival. Derived from the setup's opening set (never saved).
    bool opening{};
    // TL-16: the frames a scripted arrival still waits at frame 0 before its frame runs on. A delay past 25 starts the
    // original's counter that far below 0, and below its flight frame (25) the object stays hidden and in place.
    std::uint32_t hold{};
    friend constexpr bool operator==(const ArrivalState&, const ArrivalState&) noexcept = default;
};

// TL-16: the longest Cinematic_Hyperspace_In delay (the original's arrival counter is a signed 32-bit number).
inline constexpr std::uint32_t script_arrival_delay_max = 2147483647U;

// One frame of an arrival: a hold counts down first, then the frame runs on.
constexpr void advance_arrival(ArrivalState& state) noexcept {
    if (state.hold > 0) --state.hold;
    else ++state.frame;
}

// TL-22: a unit a script sent away flies straight on for this many frames, then leaves the battle.
inline constexpr std::uint32_t departure_frames = 90;
// The flight step of a faction that does not author one (WR-62).
inline constexpr math::Fixed default_flight_step = math::Fixed::from_raw(250 * math::Fixed::scale);

struct DepartureState {
    std::uint32_t frames_left{};
    bool keep_link{};
    friend constexpr bool operator==(const DepartureState&, const DepartureState&) noexcept = default;
};

// The arrival frame from which the arriving unit's model shows and it can be seen (WR-37, OA-06).
[[nodiscard]] constexpr std::uint32_t arrival_shown_frame(const ArrivalState& state) noexcept {
    return state.opening ? opening_arrival_visible_frame : arrival_visible_frame;
}

// PU-37, OA-06: a hit is dropped while the arriving unit is still hidden, i.e. before its shown frame
// (35 for a reinforcement, 30 for the battle-opening arrival), so a unit that can be targeted can be hurt.
[[nodiscard]] constexpr bool arrival_hides_hits(const ArrivalState& state) noexcept {
    return state.frame < arrival_shown_frame(state);
}

// PU-35: the distance an arriving unit still flies after arrival frame `frame` (0 to 149); the
// whole lane D at frame 0 and 0 from frame 149. Each d(k) is rounded to Q24, and the tail is the
// exact sum of the rounded steps.
[[nodiscard]] math::Fixed arrival_tail(std::uint32_t frame) noexcept;
// Where an arriving unit stands after `state.frame` frames: exit Ã¢Ë†â€™ direction Ãƒâ€” tail.
[[nodiscard]] core::Result<math::Vec3> arrival_position(const ArrivalState& state);
// PU-37, PU-38: how a projectile hit is taken by a unit whose arrival is `arrival` (null: not
// arriving). Nothing, the hit dropped, while it is hidden (arrival frames 0 to 34); else the
// defense modifier to add, the rules' vulnerability while the arrival frame is below
// vulnerability_frames and 0 after. This movement-record helper describes the arrival phase;
// the session's independent WR-41 timer preserves longer authored durations after landing.
[[nodiscard]] std::optional<math::Fixed> arrival_hit_defense(const ArrivalState* arrival, const EconomyRules& rules) noexcept;
// The unit vector in the plane of a yaw in degrees.
[[nodiscard]] core::Result<math::Vec3> planar_direction(math::Fixed yaw_degrees);
// The arrival lane direction of an object's own facing: its +X in the plane (+X when it points straight up or down).
[[nodiscard]] core::Result<math::Vec3> facing_direction(const math::Quat& rotation);

// --- Presentation --------------------------------------------------------------------------------

// A player's economy in a snapshot (#530): credits, population (PU-21), both queues with each
// entry's frames and, for the front, its completion frame, and the pool.
struct ReserveView {
    std::uint64_t token{};
    TypeId type{};
    std::uint32_t population{}; // WGT-19/28: original purchase type, including retained variants
    bool restricted{}; // WR-09: qualified campaign location restriction
    friend bool operator==(const ReserveView&, const ReserveView&) = default;
};
struct EconomyView {
    PlayerId player{};
    math::Fixed credits{};
    std::uint32_t population{};
    std::uint32_t population_cap{};
    std::array<std::vector<QueueEntry>, build_queue_count> queues;
    std::vector<TypeId> pool;
    std::uint64_t pool_version{};
    std::uint64_t pool_additions{};
    std::uint64_t pool_addition_frame{};
    std::vector<CompletedBuild> completed{};
    std::map<TypeId, std::uint64_t> lifetime{};
    std::uint32_t tech_level{};
    std::vector<std::uint64_t> pool_tokens{};
    friend bool operator==(const EconomyView&, const EconomyView&) = default;
    bool special_weapons_enabled{}; // WSW-12/46: per player; manual hardpoint availability remains separate.
    math::Fixed campaign_extra_releases{};
    std::vector<ReserveView> reserves{}; // local-owner rows, in current pool order
    bool reinforcement_blocked{};        // WST-43: the battle's story blocks this player's reinforcement
};

} // namespace eawr::sim::tactical
