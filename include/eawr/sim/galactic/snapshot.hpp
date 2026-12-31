#pragma once

#include "eawr/sim/galactic/events.hpp"
#include "eawr/sim/galactic/history.hpp"
#include "eawr/sim/galactic/black_market_views.hpp"
#include "eawr/sim/galactic/corruption_views.hpp"
#include "eawr/sim/galactic/hero_action_views.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/offer_book.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The published, read-only view of one completed galactic tick: the only galaxy-to-viewer
// boundary (ADR-011, ADR-019). Presentation reads this header's types and never the session.
namespace eawr::sim::galactic {

// PF #8542: the shadow view's per-snapshot income projection state (defined beside the projection, never public data).
struct IncomeProjectionBasis;

// WGA-297: derived publisher generations. A retained record also identifies its
// publisher across create/restore; these values never enter canonical bytes.
struct EconomyInputGeneration {
    std::uint64_t census{1}, accounts{1};
    // Actual per-planet income before observer presentation filtering.
    std::optional<std::vector<std::pair<PlanetId, math::Fixed>>> income;
};

// The galactic clock (ADR-013, docs/galactic-architecture.md section 2). The session tick advances
// on every step; the galactic frame only when the galaxy is serviced (not paused, no battle); the
// tactical frame is the battle's own. The fiscal window is [fiscal_start, fiscal_end) in galactic
// frames, `fiscal_cycle` the cycles completed. The speeds are pacing only.
struct GalacticClock {
    std::uint64_t session_tick{};
    std::uint64_t galactic_frame{};
    std::uint64_t tactical_frame{};
    std::uint32_t pause_depth{};
    std::uint64_t fiscal_start{};
    std::uint64_t fiscal_end{};
    std::uint64_t fiscal_cycle{};
    math::Fixed strategic_speed{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed tactical_speed{math::Fixed::from_raw(math::Fixed::scale)};
    friend constexpr bool operator==(const GalacticClock&, const GalacticClock&) noexcept = default;
};

// WGUI-35 / WGEP-04: observer-local preview, excluded from canonical state.
// Missing WGEP-06..09 components (legacy #2365) and corruption (legacy #1130)
// remain unavailable rather than being represented as a known zero.
struct PlanetIncomeForecast {
    PlanetId planet{};
    math::Fixed basic;
    std::optional<math::Fixed> actual;
    // GREF-09/13: copied component values, distinct from actual total income.
    std::optional<math::Fixed> trade;
    struct Modifier {
        TypeId source_type{};
        math::Fixed income;
        std::uint32_t ability{}; // WGEP-168: the block's authored position among the type's income blocks
        friend bool operator==(const Modifier&, const Modifier&) = default;
    };
    std::optional<std::vector<Modifier>> modifiers;
    // WGSI-11 / WGEP-12: the credits the view player's own siphon takes from this planet per income calculation (the
    // planet's income before the siphon times the siphon fraction); absent without an active siphon of the view player.
    std::optional<math::Fixed> siphoned;
    // #6680 (GIB-01..03, docs/ui/income-breakdown.md): the planet's income as the fiscal cycle computes it, one row per
    // mechanism and per income source object. The rows sum exactly to `actual`; a difference the named mechanisms do
    // not explain is an `other` row. Derived from the same pure contribution the cycle pays; never encoded or hashed.
    struct Line {
        // The corresponding identities are checkpointed in IncomeState; these values are wire-stable.
        enum class Kind : std::uint8_t { base = 0, black_market = 1, source = 2, gambling = 3,
            alignment = 4, political = 5, trade = 6, other = 7, blocked = 8 };
        Kind kind{};
        TypeId source_type{}; // source and gambling rows: the income object's type
        math::Fixed income;
        std::uint32_t ability{}; // source rows: the block's authored position (WGEP-168); other rows: 0
        EntityId source{}; // source and gambling rows: stable identity for ordering
        friend bool operator==(const Line&, const Line&) = default;
    };
    std::optional<std::vector<Line>> breakdown;
    // WGUI-192: what the view player's faction draws from a corruption on another owner's planet (WGEP-13); it is that
    // player's own income, published whatever the player knows about the planet's income.
    std::optional<math::Fixed> corruption_cut;
    friend bool operator==(const PlanetIncomeForecast&, const PlanetIncomeForecast&) = default;
};
struct EconomyForecast {
    PlayerId player{};
    // GHUD-R01: the Total label is gross away from the WGEP-17 account cap.
    // "Income display at the credit cap" in gc-hud-inventory.md is capture-needed.
    math::Fixed base, bonus, gross_total;
    // Uses the publication-time balance; intervening debits can change the clamp.
    std::optional<math::Fixed> adjusted_payment;
    std::optional<math::Fixed> trade_routes, alignment, political, corruption;
    std::vector<PlanetIncomeForecast> planets;
    // #6680 GIB-03: the view player's positive-net credit multiplier (difficulty), applied to the faction aggregate.
    std::optional<math::Fixed> credit_multiplier;
    friend bool operator==(const EconomyForecast&, const EconomyForecast&) = default;
};
// #6680 GIB-01/02: one planet's rows from its paid contribution, its basic income and its per-source rows (in summing
// order). Every row is kept, zeros included; an `other` row carries what the named rows leave unexplained, so the rows
// sum to `row.total`. Absent only on arithmetic overflow.
[[nodiscard]] std::optional<std::vector<PlanetIncomeForecast::Line>> income_breakdown_rows(
    const PlanetIncomeContribution& row, math::Fixed basic, std::span<const PlanetIncomeForecast::Line> sources);

// Immutable columns written by a native player layer; absent columns borrow the
// completed snapshot. This is a read adapter, never an authoritative owner.
struct NativeSnapshotChanges {
    // Qualified staged writes, including both ends of relocation/removal. Derived
    // invalidation only; absent means the publisher cannot prove a sparse update.
    std::optional<std::vector<PlanetId>> touched_planets{};
    std::optional<std::vector<Fleet>> fleets{};
    std::optional<std::vector<GalacticEvent>> events{};
    std::optional<FleetControlSetup> fleet_control{};
    std::shared_ptr<const MovementSetup> movement{};
    std::optional<PlayerEconomySetup> economy{};
    std::optional<ProductionSetup> production{};
    std::optional<PoliticalControlSetup> control{};
    std::optional<std::vector<PopulationTotal>> population{};
    std::optional<ObserverSetup> observer{};
    std::optional<IncomeState> income{};
    std::optional<VictoryState> victory{};
    std::optional<std::vector<ObservedProductionOffer>> production_offers{};
    std::shared_ptr<const std::vector<ObservedPlanet>> observations{};
    std::shared_ptr<const EconomyForecast> economy_forecast{};
    std::shared_ptr<const std::vector<CensusObject>> originals{}, actors{};
    std::optional<std::uint64_t> observer_generation{};
    std::shared_ptr<const EconomyInputGeneration> economy_generation{};
    std::shared_ptr<const std::vector<AbilityActorState>> ability_services{};
    // Derived cache: the income projection state of exactly this view's columns (null: not computed for this view).
    std::shared_ptr<const IncomeProjectionBasis> income_basis{};
    std::optional<std::vector<Planet>> planets{}; // ascending ID, as the completed snapshot's
    std::shared_ptr<const PlanetAccessState> planet_access{};
};

// Lazily built derived cache of one snapshot. Copying a snapshot never copies it: a copy starts empty.
class IncomeBasisCell {
public:
    IncomeBasisCell() = default;
    IncomeBasisCell(const IncomeBasisCell&) noexcept {}
    IncomeBasisCell& operator=(const IncomeBasisCell&) noexcept { return *this; }
    template<class Build> [[nodiscard]] std::shared_ptr<const IncomeProjectionBasis> get(Build&& build) const {
        const std::lock_guard lock(mutex_);
        if (!basis_) basis_ = build();
        return basis_;
    }
private:
    mutable std::mutex mutex_;
    mutable std::shared_ptr<const IncomeProjectionBasis> basis_;
};

// Sections the session shares between consecutive publications while their inputs are unchanged. A set pointer
// replaces the matching by-value constructor argument; contents are what that argument would have been.
struct SharedSnapshotSections {
    std::optional<bool> networked_transport{};
    std::shared_ptr<const HistorySnapshot> history{};
    // Observer-local display facts only; excluded from canonical/checkpoint encoding.
    std::shared_ptr<const std::vector<AbilityActorState>> ability_services{};
    std::shared_ptr<const std::vector<GalacticPlayer>> players{};
    std::shared_ptr<const std::vector<Planet>> planets{};
    std::shared_ptr<const std::vector<Route>> routes{};
    std::shared_ptr<const std::vector<Fleet>> fleets{};
    std::shared_ptr<const std::optional<FleetControlSetup>> fleet_control{};
    std::shared_ptr<const std::optional<PlayerEconomySetup>> player_economy{};
    std::shared_ptr<const std::optional<PoliticalControlSetup>> control{};
    std::shared_ptr<const std::optional<ObserverSetup>> observer{};
    std::shared_ptr<const std::optional<IncomeState>> income{};
    std::shared_ptr<const std::optional<VictoryState>> victory{};
    std::shared_ptr<const std::optional<EconomyCorruptionState>> economy_corruption{};
    std::shared_ptr<const CampaignEventFrames> event_frames{};
    std::shared_ptr<const std::vector<CorruptionMenu>> corruption_information{};
    // The lazily evaluated production-offer rows of this publication; replaces `production_offers`/`shared_production_offers`.
    std::shared_ptr<const ProductionOfferBook> production_offers{};
};

class GalacticSnapshot final {
public:
    using NativePlanetRevisions = std::map<PlanetId, std::shared_ptr<const std::vector<PlanetId>>>;
    [[nodiscard]] const GalacticSnapshot* native_root() const noexcept { return native_base_ ? native_base_.get() : this; }
    [[nodiscard]] const NativePlanetRevisions* native_planet_revisions() const noexcept { return native_planet_revisions_.get(); }
    [[nodiscard]] static std::shared_ptr<const GalacticSnapshot> native_view(
        std::shared_ptr<const GalacticSnapshot>, NativeSnapshotChanges);
    GalacticSnapshot(std::uint64_t completed_tick, GalacticClock clock, std::vector<GalacticPlayer> players,
        std::vector<Planet> planets, std::vector<Route> routes, std::vector<Fleet> fleets,
        std::vector<GalacticEvent> events, std::optional<math::Fixed> maximum_movement_distance = std::nullopt,
        std::optional<FleetControlSetup> fleet_control = std::nullopt,
        std::shared_ptr<const MovementSetup> movement = {}, std::optional<SeatControlState> seat_control = std::nullopt, std::vector<Seat> seats = {}, std::optional<PlayerEconomySetup> player_economy = std::nullopt,
        std::optional<ProductionSetup> production = std::nullopt,

        std::optional<PoliticalControlSetup> control = std::nullopt,
        std::vector<PoliticalControlEffect> control_effects = {}, std::vector<PopulationTotal> population = {}, std::optional<ObserverSetup> observer = std::nullopt,
        std::optional<IncomeState> income = std::nullopt, std::optional<VictoryState> victory = std::nullopt,
        std::vector<ObservedProductionOffer> production_offers = {},
        std::shared_ptr<const std::vector<ObservedPlanet>> observations = {},
        std::optional<EconomyForecast> economy_forecast = std::nullopt,
        std::shared_ptr<const std::vector<CensusObject>> commissioned_originals = {},
        std::optional<HeroActionMenus> hero_action_menus = std::nullopt,
        std::optional<CorruptionMenu> corruption_menu = std::nullopt,
        std::optional<EconomyCorruptionState> economy_corruption = std::nullopt,
        std::shared_ptr<const PlanetAccessState> planet_access = {},
        std::uint64_t observer_input_generation = 0,
        std::shared_ptr<const EconomyInputGeneration> economy_input_generation = {},
        std::shared_ptr<const std::vector<CensusObject>> actor_records = {},
        std::shared_ptr<const std::vector<ObservedBlackMarketMenu>> black_market_menus = {},
        std::shared_ptr<const std::vector<AbilityResult>> ability_results = {},
        std::shared_ptr<const HeroActionMenus> live_hero_action_menus = {},
        std::shared_ptr<const CorruptionMenu> live_corruption_menu = {},
        std::shared_ptr<const std::vector<CensusType>> sale_types = {},
        std::shared_ptr<const std::vector<LiveCorruptionTransition>> corruption_transitions = {},
        // The session's cached offer rows, shared by pointer while their inputs are unchanged; when set it replaces
        // `production_offers`, which the by-value path still serves for hand-built snapshots.
        std::shared_ptr<const std::vector<ObservedProductionOffer>> shared_production_offers = {},
        // The session's published production state, shared by pointer while unchanged; when set it replaces `production`.
        std::shared_ptr<const std::optional<ProductionSetup>> shared_production = {},
        // Sections shared with the previous publication; each replaces its by-value argument above.
        SharedSnapshotSections shared_sections = {}, PlayerId view_player = 0);

    [[nodiscard]] bool multiplayer() const noexcept { return native_base_ ? native_base_->multiplayer() : networked_transport_; }
    [[nodiscard]] PlayerId view_player() const noexcept { return native_base_ ? native_base_->view_player() : view_player_; }
    [[nodiscard]] const HistorySnapshot* history() const noexcept {
        return native_base_ ? native_base_->history() : history_.get();
    }

    [[nodiscard]] std::span<const CensusType> sale_types() const noexcept {
        if (native_base_) return native_base_->sale_types();
        return sale_types_ ? std::span<const CensusType>(*sale_types_) : std::span<const CensusType>{};
    }
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] const GalacticClock& clock() const noexcept;
    [[nodiscard]] std::span<const GalacticPlayer> players() const noexcept; // ascending ID
    [[nodiscard]] std::span<const Planet> planets() const noexcept;         // ascending ID
    [[nodiscard]] std::span<const Route> routes() const noexcept;           // ascending ID
    [[nodiscard]] std::optional<math::Fixed> maximum_movement_distance() const noexcept {
        if (native_base_) return native_base_->maximum_movement_distance();
        return maximum_movement_distance_;
    }
    [[nodiscard]] const std::optional<FleetControlSetup>& fleet_control() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::fleet_control)) return changes->fleet_control;
            return native_base_->fleet_control();
        }
        return *fleet_control_;
    }
    [[nodiscard]] const std::optional<PlayerEconomySetup>& player_economy() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::economy)) return changes->economy;
            return native_base_->player_economy();
        }
        return *player_economy_;
    }
    [[nodiscard]] const MovementSetup* movement() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::movement)) return changes->movement.get();
            return native_base_->movement();
        }
        return movement_.get();
    }
    [[nodiscard]] const std::optional<SeatControlState>& seat_control() const noexcept {
        if (native_base_) return native_base_->seat_control();
        return seat_control_;
    }
    [[nodiscard]] std::span<const Seat> seats() const noexcept {
        if (native_base_) return native_base_->seats();
        return seats_;
    }
    [[nodiscard]] const std::optional<ProductionSetup>& production() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::production)) return changes->production;
            return native_base_->production();
        }
        static const std::optional<ProductionSetup> none;
        return production_ ? *production_ : none;
    }
    // EVERY producer's offer rows (#9774): evaluates the whole column on first use and keeps it with the publication. Drivers,
    // the install CLI and memory accounting read this; a reader that needs one planet reads production_offers_for().
    [[nodiscard]] std::span<const ObservedProductionOffer> production_offers() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::production_offers)) return std::span<const ObservedProductionOffer>(*changes->production_offers);
            return native_base_->production_offers();
        }
        if (offer_book_) return offer_book_->all();
        return production_offers_ ? std::span<const ObservedProductionOffer>(*production_offers_)
            : std::span<const ObservedProductionOffer>{};
    }
    // One producer's offer rows (the viewer's open planet), evaluated on first use and cached per producer; equal to the
    // rows of that planet in production_offers(). Empty for a planet that is not one of the view player's admitted producers.
    [[nodiscard]] ProductionOfferRows production_offers_for(PlanetId planet) const;
    // The number of rows production_offers() holds, without evaluating any.
    [[nodiscard]] std::size_t production_offer_count() const;
    // Counters of the row cache this publication reads (null work when the rows were handed in by value).
    [[nodiscard]] ProductionOfferWork production_offer_work() const;
    // The publication holds one menu per discovered planet of the local player, sorted by planet when it is built,
    // so a lookup is a binary search instead of a scan of every menu and observation.
    [[nodiscard]] const CorruptionMenu* corruption_information(PlanetId planet) const noexcept {
        const auto* root = native_root();
        if (!root->corruption_information_) return nullptr;
        const auto& menus = *root->corruption_information_;
        const auto found = std::lower_bound(menus.begin(), menus.end(), planet,
            [](const CorruptionMenu& menu, PlanetId id) { return menu.planet < id; });
        return found != menus.end() && found->planet == planet && found->player == view_player() ? &*found : nullptr;
    }
    [[nodiscard]] const CorruptionMenu* corruption_menu() const noexcept {
        if (native_base_) return native_base_->corruption_menu();
        return corruption_menu_ ? &*corruption_menu_ : live_corruption_menu_.get();
    }
    [[nodiscard]] const HeroActionMenus* hero_action_menus() const noexcept {
        if (native_base_) return native_base_->hero_action_menus();
        return hero_action_menus_ ? &*hero_action_menus_ : live_hero_action_menus_.get();
    }
    [[nodiscard]] const std::optional<VictoryState>& victory() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::victory)) return changes->victory;
            return native_base_->victory();
        }
        return *victory_;
    }
    [[nodiscard]] std::span<const PopulationTotal> population() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::population)) return std::span<const PopulationTotal>(*changes->population);
            return native_base_->population();
        }
        return population_;
    }
    [[nodiscard]] const IncomeState* income() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::income)) return &*changes->income;
            return native_base_->income();
        }
        return *income_ ? &**income_ : nullptr;
    }
    [[nodiscard]] const EconomyCorruptionState* economy_corruption() const noexcept {
        if (native_base_) return native_base_->economy_corruption();
        return *economy_corruption_ ? &**economy_corruption_ : nullptr;
    }
    [[nodiscard]] std::span<const ObservedBlackMarketMenu> black_market_menus() const noexcept {
        if (native_base_) return native_base_->black_market_menus();
        return black_market_menus_ ? std::span<const ObservedBlackMarketMenu>(*black_market_menus_)
            : std::span<const ObservedBlackMarketMenu>{};
    }
    [[nodiscard]] const std::shared_ptr<const std::vector<ObservedBlackMarketMenu>>& black_market_publication() const noexcept {
        if (native_base_) return native_base_->black_market_publication();
        return black_market_menus_;
    }
    [[nodiscard]] const EconomyForecast* economy_forecast() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::economy_forecast)) return changes->economy_forecast.get();
            return native_base_->economy_forecast();
        }
        return economy_forecast_ ? &*economy_forecast_ : nullptr;
    }
    // Draw-only read for the fog-off reveal view (a documented deviation, DEV-31): the same forecast with the per-planet rows
    // the observer filter withheld (actual income and its breakdown for planets without income knowledge). Never consulted by
    // the sim or the AI. Every publication keeps it, reveal on or off: the console can switch the reveal on over a publication
    // that already exists (also while the game is paused, when no new one comes), and the rows are moved here, not copied.
    [[nodiscard]] const std::shared_ptr<const EconomyForecast>& unfiltered_economy_forecast() const noexcept {
        return native_base_ ? native_base_->unfiltered_economy_forecast() : unfiltered_economy_forecast_;
    }
    [[nodiscard]] const PoliticalControlSetup* control() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::control)) return &*changes->control;
            return native_base_->control();
        }
        return *control_ ? &**control_ : nullptr;
    }
    // Null in a hand-built publication that names none: its battles and owner changes are unknown, not absent.
    [[nodiscard]] const CampaignEventFrames* event_frames() const noexcept { return native_root()->event_frames_.get(); }
    [[nodiscard]] std::span<const PoliticalControlEffect> control_effects() const noexcept {
        if (native_base_) return native_base_->control_effects();
        return control_effects_;
    }
    [[nodiscard]] const std::optional<ObserverSetup>& observer() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::observer)) return changes->observer;
            return native_base_->observer();
        }
        return *observer_;
    }
    [[nodiscard]] std::span<const ObservedPlanet> observations() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::observations)) return std::span<const ObservedPlanet>(*changes->observations);
            return native_base_->observations();
        }
        return observations_ ? std::span<const ObservedPlanet>(*observations_) : std::span<const ObservedPlanet>{};
    }
    [[nodiscard]] const PlanetAccessState* planet_access() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::planet_access)) return changes->planet_access.get();
            return native_base_->planet_access();
        }
        return planet_access_.get();
    }
    // Derived cache identity, deliberately excluded from canonical state.
    [[nodiscard]] std::uint64_t observer_input_generation() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::observer_generation)) return *changes->observer_generation;
            return native_base_->observer_input_generation();
        }
        return observer_input_generation_;
    }
    // The income projection state of this snapshot's own columns: the one a native view published, else built once by
    // `build()` (a function of this snapshot's columns only) and kept. Derived cache, excluded from every hash and byte stream.
    template<class Build> [[nodiscard]] std::shared_ptr<const IncomeProjectionBasis> income_basis(Build&& build) const {
        if (native_changes_ && native_changes_->income_basis) return native_changes_->income_basis;
        return income_basis_cell_.get(std::forward<Build>(build));
    }
    [[nodiscard]] const std::shared_ptr<const EconomyInputGeneration>& economy_input_generation() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::economy_generation)) return changes->economy_generation;
            return native_base_->economy_input_generation();
        }
        return economy_input_generation_;
    }
    // Original identities of commissioned nested forces; locations remain in live presence.
    [[nodiscard]] std::span<const CensusObject> commissioned_originals() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::originals)) return std::span<const CensusObject>(*changes->originals);
            return native_base_->commissioned_originals();
        }
        return commissioned_originals_ ? std::span<const CensusObject>(*commissioned_originals_) : std::span<const CensusObject>{};
    }
    [[nodiscard]] std::span<const CensusObject> actor_records() const noexcept {
        if (native_base_) {
            if (const auto* changes = native_column(NativeColumn::actors)) return std::span<const CensusObject>(*changes->actors);
            return native_base_->actor_records();
        }
        return actor_records_ ? std::span<const CensusObject>(*actor_records_) : std::span<const CensusObject>{};
    }
    [[nodiscard]] core::Result<TypeId> current_type(EntityId) const;
    [[nodiscard]] core::Result<bool> actor_combat_skip(EntityId) const;
    [[nodiscard]] core::Result<bool> fleet_combat_skip(FleetId) const;
    [[nodiscard]] core::Result<bool> actor_garrison(EntityId) const;
    [[nodiscard]] std::span<const Fleet> fleets() const noexcept;           // ascending ID
    // This tick's events in commit order (canonical command order for command events).
    [[nodiscard]] std::span<const GalacticEvent> events() const noexcept;
    [[nodiscard]] std::span<const AbilityResult> ability_results() const noexcept {
        if (native_base_) return native_base_->ability_results();
        return ability_results_ ? std::span<const AbilityResult>(*ability_results_) : std::span<const AbilityResult>{};
    }
    [[nodiscard]] std::span<const AbilityActorState> ability_services() const noexcept {
        if (native_base_) {
            // Native overlays inherit the base view context. A different canonical
            // observer policy cannot relabel its inherited service publication.
            const auto* changes = native_column(NativeColumn::ability_services);
            const auto& scope = changes && changes->observer ? changes->observer : native_base_->observer();
            if (observer() && (!scope || observer()->human_observers != scope->human_observers
                || observer()->solo_reference_human != scope->solo_reference_human)) return {};
            if (changes) return *changes->ability_services;
            return native_base_->ability_services();
        }
        return ability_services_ ? std::span<const AbilityActorState>(*ability_services_) : std::span<const AbilityActorState>{};
    }
    // WGP-19/47: committed transitions admitted for this publication's observer.
    [[nodiscard]] std::span<const LiveCorruptionTransition> corruption_transitions() const noexcept {
        if (native_base_) {
            if (!observer() || !native_base_->observer()
                || observer()->human_observers != native_base_->observer()->human_observers) return {};
            return native_base_->corruption_transitions();
        }
        return corruption_transitions_ ? std::span<const LiveCorruptionTransition>(*corruption_transitions_)
            : std::span<const LiveCorruptionTransition>{};
    }
    // #10260: the name of the first thing this publication shows differently from `shown`; empty when nothing does, so a
    // presenter of a paused galaxy can keep what it drew. The session tick and the AI's input generations are not shown.
    // A column publications share costs a storage compare; a rebuilt one compares by value. Never saved or hashed.
    // Both publications must be alive, which keeps their storage addresses apart.
    [[nodiscard]] std::string_view display_change_since(const GalacticSnapshot& shown) const;
    [[nodiscard]] std::vector<std::uint8_t> canonical_bytes() const;
    [[nodiscard]] std::string sha256() const;

private:
    // #10260: a member added here is compared in display_change_since, or named as never shown in
    // tests/galactic/snapshot_display_columns_check.py; galactic_snapshot_display_columns fails until it is one of both.
    std::shared_ptr<const HistorySnapshot> history_; // per-viewer publication, excluded from canonical bytes
    GalacticSnapshot() = default;
    bool networked_transport_{};
    PlayerId view_player_{}; // publication context, excluded from canonical bytes
    std::shared_ptr<const std::vector<AbilityResult>> ability_results_;
    std::shared_ptr<const std::vector<AbilityActorState>> ability_services_;
    std::shared_ptr<const std::vector<LiveCorruptionTransition>> corruption_transitions_;
    std::uint64_t completed_tick_{};
    GalacticClock clock_{};
    std::shared_ptr<const std::vector<CensusType>> sale_types_;
    std::shared_ptr<const std::vector<CensusObject>> commissioned_originals_;
    std::shared_ptr<const std::vector<CensusObject>> actor_records_;
    std::shared_ptr<const std::vector<GalacticPlayer>> players_;
    std::shared_ptr<const std::vector<Planet>> planets_;
    std::shared_ptr<const std::vector<Route>> routes_;
    std::shared_ptr<const std::vector<Fleet>> fleets_;
    std::vector<GalacticEvent> events_;
    std::optional<math::Fixed> maximum_movement_distance_;
    std::shared_ptr<const std::optional<FleetControlSetup>> fleet_control_;
    std::shared_ptr<const MovementSetup> movement_;
    std::optional<SeatControlState> seat_control_;
    std::vector<Seat> seats_;
    std::shared_ptr<const std::optional<PlayerEconomySetup>> player_economy_;
    std::shared_ptr<const std::optional<ProductionSetup>> production_;
    std::shared_ptr<const std::optional<PoliticalControlSetup>> control_;
    std::vector<PoliticalControlEffect> control_effects_;
    std::vector<PopulationTotal> population_;
    std::shared_ptr<const std::optional<ObserverSetup>> observer_;
    std::shared_ptr<const std::vector<ObservedPlanet>> observations_;
    std::shared_ptr<const std::optional<IncomeState>> income_;
    std::shared_ptr<const std::optional<VictoryState>> victory_;
    // Derived observer-local presentation data, excluded from canonical bytes.
    std::shared_ptr<const std::vector<ObservedProductionOffer>> production_offers_;
    std::shared_ptr<const ProductionOfferBook> offer_book_;
    std::optional<EconomyForecast> economy_forecast_;
    std::shared_ptr<const EconomyForecast> unfiltered_economy_forecast_;
    // Derived observer-local prepared facts; the campaign host remains a seam.
    std::optional<HeroActionMenus> hero_action_menus_;
    std::shared_ptr<const HeroActionMenus> live_hero_action_menus_;
    std::shared_ptr<const std::optional<EconomyCorruptionState>> economy_corruption_;
    std::shared_ptr<const std::vector<ObservedBlackMarketMenu>> black_market_menus_;
    std::optional<CorruptionMenu> corruption_menu_;
    std::shared_ptr<const CorruptionMenu> live_corruption_menu_;
    std::shared_ptr<const std::vector<CorruptionMenu>> corruption_information_;
    std::shared_ptr<const CampaignEventFrames> event_frames_; // excluded from canonical bytes, like the state hash
    std::shared_ptr<const PlanetAccessState> planet_access_;
    std::uint64_t observer_input_generation_{};
    std::shared_ptr<const EconomyInputGeneration> economy_input_generation_;
    std::shared_ptr<const GalacticSnapshot> native_base_{};
    std::shared_ptr<const NativePlanetRevisions> native_planet_revisions_{};
    std::shared_ptr<const NativeSnapshotChanges> native_changes_{};
    IncomeBasisCell income_basis_cell_{};
    // Flattened immutable column owners: no predecessor snapshot recursion.
    enum class NativeColumn : std::size_t { fleets, events, fleet_control, movement, economy, production, control, population, observer, income, victory, production_offers, observations, economy_forecast, originals, actors, observer_generation, economy_generation, ability_services, planets, planet_access, count };
    std::array<std::shared_ptr<const NativeSnapshotChanges>, static_cast<std::size_t>(NativeColumn::count)> native_columns_{};
    [[nodiscard]] const NativeSnapshotChanges* native_column(NativeColumn column) const noexcept {
        return native_columns_[static_cast<std::size_t>(column)].get();
    }
    [[nodiscard]] const void* offer_rows_identity() const noexcept;
};

// WGS-P10: whether a human controls the faction now, as follow_faction_control reads it. Nothing without the seat-control policy
// (a campaign of one player): the setup's seats decide there.
[[nodiscard]] inline std::optional<bool> human_controls(const GalacticSnapshot& snapshot, const PlayerId player) {
    if (const auto& state = snapshot.seat_control())
        for (const auto& row : state->control.controllers) if (row.player == player) return row.kind == FactionControl::human;
    return std::nullopt;
}

// Immutable owning facts for partitioned consumers; no static type fallback.
[[nodiscard]] core::Result<bool> actor_combat_skip(std::span<const CensusObject>, EntityId,
    const MovementSetup*, std::span<const Fleet> = {});
[[nodiscard]] core::Result<bool> fleet_combat_skip(const Fleet&, std::span<const CensusObject>, const MovementSetup*);
} // namespace eawr::sim::galactic
