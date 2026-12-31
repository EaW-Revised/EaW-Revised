#pragma once
#include "eawr/core/gc_profile.hpp"
#include "eawr/diagnostics/gc_memory.hpp"

#include "eawr/core/record_digest.hpp"

// WGA-06/07/62/65/80: campaign perception owns copied completed inputs.
// Execution routes and goal membership are separate owning-service inputs.
#include "ai_engine.hpp"
#include "ai_find_target.hpp"
#include "galactic_ai_markup.hpp"
#include "galactic_ai_reader.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include <atomic>
#include <deque>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace eawr::campaign { struct ModeTimelineSnapshot; }

namespace eawr::script::foc::ai {
namespace galactic = sim::galactic;

// B-U05: only the derived execution restore owner can admit this query.
class DerivedExecutionRestore;
struct GalacticPlayerFacts {
    tactical::PlayerId player{}, team{};
    std::string faction, difficulty;
    bool neutral{}, ai{}, human{};
    galactic::PlanetId home{};
    // The campaign assigns this player an AI player type, so its perception can be asked (WGA-80). `ai` says that the computer gives
    // its orders. Derived from the campaign's data: neither saved nor part of the content identity.
    bool profile{};
    // WGA-431: the enemy this player's questions read, chosen once at the campaign's start; chosen and empty means it has none.
    // Derived from the campaign's data and its starting plan, which a save must match, so it is not saved here.
    bool enemy_chosen{};
    std::optional<tactical::PlayerId> enemy{};
};
struct GalacticIndigenousPotential {
    tactical::TypeId type{};
    std::uint64_t categories{};
    Real power{};
    std::vector<galactic::PlayerId> affiliations;
};
struct GalacticPlanetFacts {
    galactic::PlanetId planet{};
    std::string name;
    tactical::TypeId type{};
    // Already normalized by the qualified authoring provider. Missing is unknown.
    std::optional<Real> base_income, maximum_structure_slots, maximum_ground_level;
    // WGA-184: potential indigenous contributions need qualified type/faction facts.
    std::optional<std::vector<std::pair<std::uint64_t, Real>>> enemy_indigenous;
    std::optional<std::vector<GalacticIndigenousPotential>> indigenous_potential;
    bool retains_residual_influence{true}; // authored planet type flag (default true, as the constructor default)
};
// `type` 0 is a null reference: the authored name resolves to no type (RGC-22). The row keeps it, so tier selection still
// sees the row (RGC-23), and the force readers skip it (RGC-24).
struct GalacticForceSpawn { tactical::TypeId type{}; std::int32_t count{}; };
struct GalacticObjectTraits { bool hero{}, named_hero{}; };
struct GalacticForceType {
    tactical::TypeId type{};
    std::uint64_t categories{};
    Real power{}; // WGA-182: original type metric, rounded once to single precision
    Real max_attack_distance{}, min_attack_distance{}; // GA-14: Targeting_Max_Attack_Distance and _Min_Attack_Distance (0 when absent)
    std::array<std::vector<GalacticForceSpawn>, 6> starting_spawns;
    bool space_weapon{};
    bool transport{}; // WGA-187: space bitfields inspect payload instead of carrier type
    std::optional<std::uint64_t> space_structure_categories;
    std::optional<GalacticObjectTraits> object_traits;
};
// WGA-289/291/293/296: inherited generic type values, before location/player
// discounts. Resolved constructor omissions are zero (WGA-291).
struct GalacticEconomyType {
    tactical::TypeId type{};
    Real generic_price{}, generic_seconds{};
    std::optional<Real> maintenance;
    std::vector<std::string> affiliations;
    std::uint32_t tech_level{}, advances_tech{};
    bool initially_locked{}, ground_unit{}, space_unit{}, ground_structure{}, space_structure{}, built_on_ground{};
};
// proportion: the category's share of the player's budget (the normalised category weight, WGA-69), read by Variable_Self.BudgetAllocation.
struct GalacticBudgetCategory { Real income{}, resources{}, proportion{}; };
struct GalacticBudgetPlayer {
    tactical::PlayerId player{};
    Real income{}; // WGA-293: retained last-service rate, never a forecast
    std::map<std::uint32_t, GalacticBudgetCategory> categories;
};
struct GalacticBudgetBuild {
    galactic::PlanetId planet{};
    tactical::TypeId type{};
    enum class Status { unassigned, salvage, goal, finished } status{Status::unassigned};
    Real cost_to_completion{}, spendable{}, budget_seconds{};
    tactical::PlayerId builder{};
    galactic::ProductionDomain channel{};
    sim::EntityId build{}; // WGA-354: actual head correlation, never type alone
};
struct GalacticEconomyRuntime {
    std::uint64_t completed_tick{};
    std::optional<std::int32_t> timeline;
    std::vector<GalacticBudgetPlayer> budgets;
    // WGA-293: absence means no task only for a complete producer publication.
    bool build_tasks_complete{};
    std::vector<GalacticBudgetBuild> builds;
    // WGA-449: live integer credit getter, copied from the owning fiscal and
    // destruction state. It excludes bonuses, corruption and income blocking.
    std::map<galactic::PlanetId, std::int64_t> base_credits;
    std::shared_ptr<const std::vector<GalacticBudgetPlayer>> budget_publication{};
    std::shared_ptr<const std::vector<GalacticBudgetBuild>> build_publication{};
    [[nodiscard]] std::span<const GalacticBudgetPlayer> budget_rows() const noexcept {
        return budget_publication ? std::span<const GalacticBudgetPlayer>(*budget_publication) : budgets;
    }
    [[nodiscard]] std::span<const GalacticBudgetBuild> build_rows() const noexcept {
        return build_publication ? std::span<const GalacticBudgetBuild>(*build_publication) : builds;
    }
};
// WGA-294/295: only the genuinely fresh, pre-service boundary has these zeros.
[[nodiscard]] std::shared_ptr<const GalacticEconomyRuntime> fresh_economy_runtime(
    std::span<const GalacticPlayerFacts>);
struct GalacticPerceptionSetup {
    std::uint32_t seed{}, logical_fps{30};
    bool uses_fog{};
    std::optional<Real> maximum_ground_level, maximum_space_level;
    std::vector<GalacticPlayerFacts> players;
    // WGS-89 directed setup relation, derived from authored faction lists.
    std::optional<std::vector<galactic::NestedCreationRelation>> enemy_relations;
    std::vector<GalacticPlanetFacts> planets;
    std::vector<AiType> types; // original campaign type IDs, not tactical deployment IDs
    // WGA-65: absent interval means uncached; do not invent a common timeout.
    std::map<std::string, Real, std::less<>> cache_intervals;
    std::vector<GalacticForceType> force_types;
    std::optional<Real> maximum_fleet_distance; // authored MaximumFleetMovementDistance
    std::optional<Real> trade_movement_factor; // WGA-490, global TradeRouteMovementFactor
    std::optional<Real> path_maximum_distance; // WGA-490 raw binary32 authoring for path weights
    bool path_coefficients_requested{}; // loaded equations, never a mod/file-name allowlist
    std::optional<Real> maximum_political_control; // authored MaximumPoliticalControl, WGA-475 divisor
    std::vector<GalacticEconomyType> economy_types; // WGEP-149: supplied in registration order
    bool economy_types_complete{};
    std::map<tactical::PlayerId, Real> faction_maintenance;
    std::optional<bool> is_story_campaign; // WGA-423: immutable authored campaign state.
    std::map<tactical::PlayerId, GalacticMarkupHints> markup_hints;
    std::vector<std::string> markup_diagnostics;
    std::vector<std::string> spawn_diagnostics; // starting-spawn names that resolve to no type, kept as null references
};
// Derived, immutable name -> type ID lookup over a setup's type table. The caller passes the table already sorted by
// type ID; the first row of each upper-cased name wins, exactly as a front-to-back scan would. Never serialized or
// digested; built once per world and read concurrently without locks.
class GalacticTypeNames {
public:
    GalacticTypeNames() = default;
    explicit GalacticTypeNames(std::span<const AiType> sorted_types);
    // Zero when the (upper-cased) name matches no type.
    [[nodiscard]] tactical::TypeId find(std::string_view upper_cased) const;
private:
    struct NameHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view text) const noexcept { return std::hash<std::string_view>{}(text); }
    };
    std::unordered_map<std::string, tactical::TypeId, NameHash, std::equal_to<>> by_name_;
};
// Every PARAMETER_TYPE binding in binding order, each resolved by name (zero when unknown, duplicates kept);
// nullopt when there is none or one is not a string.
[[nodiscard]] std::optional<std::vector<tactical::TypeId>> selected_type_ids(
    const GalacticTypeNames&, const std::vector<Binding>& bindings);
struct GalacticExecutionRoute {
    tactical::PlayerId player{};
    galactic::PlanetId source{}, candidate{};
    bool empty{};
    Real distance{}, threat{}, prefix_threat{};
};
// An immutable ordered planet list that the rows holding it share. Copying a row copies a pointer, not the ids; an empty
// list holds no storage. Read-only, so a list is never edited in place after another row has seen it.
class SharedPlanetList {
public:
    using Ids = std::vector<galactic::PlanetId>;
    SharedPlanetList() = default;
    SharedPlanetList(Ids ids) : ids_(ids.empty() ? nullptr : std::make_shared<const Ids>(std::move(ids))) {}
    SharedPlanetList(std::initializer_list<galactic::PlanetId> ids) : SharedPlanetList(Ids(ids)) {}
    explicit SharedPlanetList(std::shared_ptr<const Ids> ids) : ids_(ids && !ids->empty() ? std::move(ids) : nullptr) {}
    [[nodiscard]] const Ids& get() const noexcept { return ids_ ? *ids_ : none(); }
    operator const Ids&() const noexcept { return get(); } // NOLINT(google-explicit-constructor): reads like the vector it replaces
    [[nodiscard]] auto begin() const noexcept { return get().begin(); }
    [[nodiscard]] auto end() const noexcept { return get().end(); }
    [[nodiscard]] std::size_t size() const noexcept { return ids_ ? ids_->size() : 0; }
    [[nodiscard]] bool empty() const noexcept { return !ids_; }
    [[nodiscard]] galactic::PlanetId front() const { return get().front(); }
    void clear() noexcept { ids_.reset(); }
    friend bool operator==(const SharedPlanetList& a, const SharedPlanetList& b) noexcept {
        return a.ids_ == b.ids_ || a.get() == b.get();
    }
private:
    static const Ids& none() noexcept { static const Ids empty; return empty; }
    std::shared_ptr<const Ids> ids_;
};
struct GalacticGoalReach {
    tactical::PlayerId player{};
    galactic::PlanetId source{};
    std::string policy;
    SharedPlanetList production_sites;
    friend bool operator==(const GalacticGoalReach&, const GalacticGoalReach&) = default;
};
// Derived lookup over GalacticConnectivity::goal_reach, rebuilt when the rows change. Policies are
// canonicalised once here (trimmed query / upper-cased row spelling) so a query is a binary search.
enum class GoalReachPolicy : std::uint8_t { friendly_only, friendly_ignore_threat, enemy_destination,
    enemy_undefended, single_hop_disconnected, any };
[[nodiscard]] std::optional<GoalReachPolicy> goal_reach_policy(std::string_view upper_cased);
struct GalacticGoalReachIndex {
    struct Entry {
        tactical::PlayerId player{};
        galactic::PlanetId source{};
        GoalReachPolicy policy{};
        std::uint32_t row{}; // index into goal_reach; the lowest row of a duplicated key wins
    };
    std::vector<Entry> entries; // sorted by (player, source, policy, row)
    [[nodiscard]] static GalacticGoalReachIndex build(const std::vector<GalacticGoalReach>& rows);
    [[nodiscard]] const Entry* find(tactical::PlayerId, galactic::PlanetId, GoalReachPolicy) const;
};
// Rows that copies of a publication share until one copy is edited. Copying holds a pointer, not the rows; reads see a
// const vector, and every edit first detaches a shared copy, so one publication never changes under another.
template<class Row> class SharedRows {
public:
    using Rows = std::vector<Row>;
    SharedRows() = default;
    SharedRows(Rows rows) : rows_(rows.empty() ? nullptr : std::make_shared<Rows>(std::move(rows))) {} // NOLINT(google-explicit-constructor)
    SharedRows(std::initializer_list<Row> rows) : SharedRows(Rows(rows)) {}
    [[nodiscard]] const Rows& get() const noexcept { return rows_ ? *rows_ : none(); }
    operator const Rows&() const noexcept { return get(); } // NOLINT(google-explicit-constructor): reads like the vector it replaces
    [[nodiscard]] auto begin() const noexcept { return get().begin(); }
    [[nodiscard]] auto end() const noexcept { return get().end(); }
    [[nodiscard]] std::size_t size() const noexcept { return rows_ ? rows_->size() : 0; }
    [[nodiscard]] bool empty() const noexcept { return !rows_ || rows_->empty(); }
    [[nodiscard]] const Row& operator[](std::size_t index) const { return get()[index]; }
    [[nodiscard]] Row& front() { return edit().front(); }
    void push_back(Row row) { edit().push_back(std::move(row)); }
    template<class It> void append(It first, It last) { auto& rows = edit(); rows.insert(rows.end(), first, last); }
    void clear() noexcept { rows_.reset(); }
    // True when both publications hold the very same rows (no walk needed).
    [[nodiscard]] bool shares(const SharedRows& other) const noexcept { return rows_ == other.rows_; }
    friend bool operator==(const SharedRows& a, const SharedRows& b) {
        return a.rows_ == b.rows_ || a.get() == b.get();
    }
private:
    Rows& edit() {
        if (!rows_) rows_ = std::make_shared<Rows>();
        else if (rows_.use_count() > 1) rows_ = std::make_shared<Rows>(*rows_);
        return *rows_;
    }
    static const Rows& none() noexcept { static const Rows empty; return empty; }
    std::shared_ptr<Rows> rows_;
};
struct GalacticConnectivity {
    std::uint64_t revision{};
    bool execution_available{}; // E has published a complete route generation
    std::vector<GalacticExecutionRoute> execution_routes;
    SharedRows<GalacticGoalReach> goal_reach;
    // WGA-194: producer-owned potential island paths, separate from execution costs.
    struct Island { tactical::PlayerId player{}; galactic::PlanetId planet{}; bool least_force{}, largest{}; };
    std::vector<Island> island_paths;
    // WGA-476: per AI player, the two largest disconnected components by Friendly_Ignore_Threat production-site count.
    // -1 means fewer than two components or no published pair (retail reset value).
    struct IslandSizes { tactical::PlayerId player{}; std::int32_t largest{-1}, second{-1}; };
    std::vector<IslandSizes> island_sizes;
    std::set<sim::EntityId> stealth_fleets; // live fleet stealth predicate, WGA-185
    // Each immutable matrix is owned by one player and replaced only on its
    // deadline. Synthetic callers may continue to supply the flat rows above.
    std::map<tactical::PlayerId, std::shared_ptr<const std::vector<GalacticExecutionRoute>>> player_routes{};
};

// WGA-490/491: copied allegiance and geometry for one player's path coefficients.
// This graph is independent of execution's packed force/threat matrix.
struct PathCoefficientPlanet {
    galactic::PlanetId planet{};
    math::Vec3 position;
    bool allied{};
    friend bool operator==(const PathCoefficientPlanet&, const PathCoefficientPlanet&) = default;
};
struct PathCoefficientInput {
    std::vector<PathCoefficientPlanet> planets; // retained object-query order
    std::vector<std::pair<galactic::PlanetId, galactic::PlanetId>> trades;
    Real maximum_distance{}, trade_movement_factor{};
    bool internal{};
};
struct PathCoefficient {
    galactic::PlanetId planet{};
    Real value{};
};
[[nodiscard]] core::Result<std::vector<PathCoefficient>> build_path_coefficients(const PathCoefficientInput&,
    std::vector<std::string>* diagnostics = nullptr);

// Full context/binding equality, not a hash alone (WGA-65).
struct GalacticCacheKey {
    tactical::PlayerId player{};
    std::optional<tactical::PlayerId> enemy, human;
    galactic::PlanetId planet{};
    std::vector<std::string> tokens;
    std::vector<Binding> bindings;
    friend bool operator==(const GalacticCacheKey&, const GalacticCacheKey&);
    friend bool operator<(const GalacticCacheKey&, const GalacticCacheKey&);
};
struct GalacticCachedValue {
    GalacticCacheKey key;
    Real value{}, interval{};
    std::uint64_t frame{};
};

struct GalacticBindingId {
    // Numeric equality treats signed zeros alike. Keep their individual bit
    // spellings as well so different native records retain identical bytes.
    std::uint64_t identity{}, spelling{};
    friend bool operator==(GalacticBindingId a, GalacticBindingId b) { return a.identity == b.identity; }
    friend bool operator<(GalacticBindingId a, GalacticBindingId b) { return a.identity < b.identity; }
};
struct GalacticInternedKey {
    tactical::PlayerId player{};
    std::optional<tactical::PlayerId> enemy{}, human{};
    galactic::PlanetId planet{};
    std::uint64_t token{};
    GalacticBindingId binding{};
    friend bool operator==(const GalacticInternedKey&, const GalacticInternedKey&) = default;
    friend bool operator<(const GalacticInternedKey& a, const GalacticInternedKey& b) {
        return std::tie(a.player, a.enemy, a.human, a.planet, a.token, a.binding)
            < std::tie(b.player, b.enemy, b.human, b.planet, b.token, b.binding);
    }
};
struct GalacticInternedValue {
    GalacticInternedKey key{};
    Real value{}, interval{};
    std::uint64_t frame{};
};
// Borrowed token-reader input; retained records own only the compact key above.
struct GalacticQueryKey {
    tactical::PlayerId player{};
    std::optional<tactical::PlayerId> enemy{}, human{};
    galactic::PlanetId planet{};
    const std::vector<std::string>& tokens;
    const std::vector<Binding>& bindings;
    std::uint64_t token{};
};
struct GalacticVisibility {
    tactical::PlayerId player{};
    galactic::PlanetId planet{};
    bool visible{true};
    std::uint64_t last_observed{};
    std::uint32_t mask{}; // zero: explicit fixture visibility, otherwise qualified WGUI bit
};
[[nodiscard]] std::uint32_t galactic_visibility_mask(std::span<const std::string>);
// Remembered rows the publication bind drops when the connectivity changes (the connecting-path getters).
[[nodiscard]] bool galactic_connectivity_token(std::span<const std::string>);
// Remembered strength rows that bound the force deadline (presence and the two strength totals of the target).
[[nodiscard]] bool galactic_force_deadline_token(std::span<const std::string>);
struct GalacticStoryFlag {
    tactical::PlayerId player{};
    galactic::PlanetId planet{}; // zero is an untargeted flag, never a wildcard
    std::string name;
};
struct GalacticHint {
    tactical::PlayerId player{};
    std::string planet, name;
    Real value{};
};
// One player evaluator's synchronized frame of a planet event (GGL-02 space conflict, WGA-513 change of owner).
struct GalacticPlanetStamp {
    tactical::PlayerId player{};
    galactic::PlanetId planet{};
    std::uint64_t frame{};
};
// WGA-517: one player evaluator's frame of the last conflict it took part in. Roles keep the original's save order.
enum class GalacticConflictRole : std::uint32_t { space_defender, space_attacker, ground_defender, ground_attacker };
struct GalacticRoleStamp {
    tactical::PlayerId player{};
    GalacticConflictRole role{};
    std::uint64_t frame{};
};
struct GalacticPerceptionState {
    // F archives these value records with its versioned manager state.
    std::vector<GalacticCachedValue> cache;
    std::vector<GalacticVisibility> visibility;
    std::vector<GalacticStoryFlag> flags;
    std::vector<GalacticHint> hints;
    std::vector<GalacticPlanetStamp> space_conflicts;
    std::vector<GalacticPlanetStamp> conversions;
    std::vector<GalacticPlanetStamp> ground_conflicts;
    std::vector<GalacticRoleStamp> conflict_roles;
};
struct GalacticPerceptionWork {
    std::uint64_t prepared_planets{}, prepared_objects{}, prepared_routes{}, producer_offers{};
    std::uint64_t force_terms{}, neighbourhood_pairs{};
    std::uint64_t economy_planets{}, economy_objects{}, economy_rebuilds{};
    std::uint64_t producer_offer_preparations{};
    std::uint64_t prepared_force_planets{};
};

class GalacticWorld final : public World, public galactic_ai::TrackedStateContributor {
    struct BoundState;
public:
    class PhaseSavepoint {
    public:
        struct Work { std::size_t player_headers{}, cache_rows{}, visibility_rows{}, flag_rows{}, conflict_rows{}, coefficient_graphs{}; };
        ~PhaseSavepoint();
        PhaseSavepoint(const PhaseSavepoint&) = delete;
        PhaseSavepoint& operator=(const PhaseSavepoint&) = delete;
        [[nodiscard]] Work work() const noexcept;
        [[nodiscard]] core::Result<void> commit();
        [[nodiscard]] core::Result<void> rollback();
    private:
        struct Saved;
        explicit PhaseSavepoint(std::unique_ptr<Saved>);
        std::unique_ptr<Saved> saved_;
        friend class GalacticWorld;
    };
    // The owner and executor outlive the token; begin/settle are serial and
    // worker callbacks must join before settlement. Only first-written rows
    // copy; no native archive or entity-domain scan on begin.
    [[nodiscard]] core::Result<std::unique_ptr<PhaseSavepoint>> begin_phase(const sim::PartitionExecutor&);
    explicit GalacticWorld(GalacticPerceptionSetup setup);
    [[nodiscard]] core::Result<void> prepare_player_frontiers(const sim::PartitionExecutor&,
        std::span<const tactical::PlayerId> players);
    class PlayerFrontier {
    public:
        PlayerFrontier(const PlayerFrontier&) = delete;
        PlayerFrontier& operator=(const PlayerFrontier&) = delete;
        ~PlayerFrontier();
    private:
        friend class GalacticWorld;
        PlayerFrontier(GalacticWorld&, tactical::PlayerId);
        const GalacticWorld* previous_world_{};
        BoundState* previous_frontier_{};
        std::unique_lock<std::recursive_mutex> lock_;
    };
    [[nodiscard]] PlayerFrontier player_frontier(tactical::PlayerId player) { return PlayerFrontier(*this, player); }

    // Nested equation reads do no locking; battle-child equations serialize
    // outside the parent's owner scope. A phase the owner waits on must never
    // query parent perception while owner_reads() holds query_mutex_.
    class SequentialReads {
    public:
        SequentialReads(const SequentialReads&) = delete;
        SequentialReads(SequentialReads&&) = delete;
        ~SequentialReads() {
            if (owner_world_) {
                owner_world_->legacy_owner_reads_.fetch_sub(1, std::memory_order_release);
                owner_world_->owner_reads_.fetch_sub(1, std::memory_order_release);
            }
            active_world_ = previous_;
        }
    private:
        friend class GalacticWorld;
        explicit SequentialReads(const GalacticWorld& world, bool owner = false)
            : lock_(world.query_lock()), previous_(active_world_), owner_world_(owner ? &world : nullptr) {
            active_world_ = &world;
            if (owner_world_) {
                owner_world_->legacy_owner_reads_.fetch_add(1, std::memory_order_release);
                owner_world_->owner_reads_.fetch_add(1, std::memory_order_release);
            }
        }
        std::unique_lock<std::recursive_mutex> lock_;
        const GalacticWorld* previous_{};
        const GalacticWorld* owner_world_{};
    };
    [[nodiscard]] SequentialReads sequential_reads() const { return SequentialReads(*this); }
    [[nodiscard]] SequentialReads owner_reads() const { return SequentialReads(*this, true); }
    // ADR-009: the serial partitioned_reads() prologue freezes shared economy inputs before these
    // disjoint player scopes open. Nested equation reads inherit the player's ownership.
    class PlayerReads {
    public:
        PlayerReads(const PlayerReads&) = delete;
        PlayerReads(PlayerReads&&) = delete;
        ~PlayerReads();
    private:
        friend class GalacticWorld;
        PlayerReads(const GalacticWorld&, tactical::PlayerId);
        const GalacticWorld& world_;
        std::unique_lock<std::recursive_mutex> lock_;
        const GalacticWorld* previous_world_{};
        const GalacticWorld* previous_player_world_{};
        tactical::PlayerId previous_player_{};
    };
    [[nodiscard]] PlayerReads sequential_reads(tactical::PlayerId player) const { return PlayerReads(*this, player); }
    [[nodiscard]] PlayerReads owner_reads(tactical::PlayerId player) const { return PlayerReads(*this, player); }
    // A serial run of ordinary perception reads of one player. The guard, the player check and the economy refresh that
    // every read repeats are made once, before the first read; each read is otherwise exactly perception(). Nothing a
    // read stores feeds the economy refresh, so the refreshed copy holds for the whole run.
    class ReadBatch {
    public:
        ReadBatch(const GalacticWorld& world, tactical::PlayerId owner)
            : world_(world), owner_(owner), reads_(world.sequential_reads()),
              ready_(world.bound().snapshot_ && world.player(owner) && world.refresh_economy_runtime()) {}
        ReadBatch(const ReadBatch&) = delete;
        ReadBatch& operator=(const ReadBatch&) = delete;
        [[nodiscard]] std::optional<Real> perception(const Engine&, const Equation&, const Context&, AiRandom&) const;
    private:
        const GalacticWorld& world_;
        tactical::PlayerId owner_;
        SequentialReads reads_;
        bool ready_;
    };
    // What a run of ordinary remembered reads of one player depended on. A read that a remembered row serves again
    // (same value, no store) leaves this replayable; a read that evaluates, refuses or bypasses the remembered rows does
    // not. `through` is the earliest expiry among the serving rows, so the run is served again from the same rows at
    // every frame the expiry has not passed, provided the visibility revision below has not moved.
    struct ReadTrace {
        std::optional<Real> through;
        bool replayable{true};
        [[nodiscard]] bool serves(std::uint64_t frame) const;
    };
    class TracedReads {
    public:
        TracedReads(const TracedReads&) = delete;
        TracedReads& operator=(const TracedReads&) = delete;
        TracedReads(TracedReads&& other) noexcept : slot_(std::exchange(other.slot_, nullptr)), previous_(other.previous_) {}
        ~TracedReads() { if (slot_) *slot_ = previous_; }
    private:
        friend class GalacticWorld;
        TracedReads(ReadTrace*& slot, ReadTrace& trace) noexcept : slot_(&slot), previous_(slot) { slot = &trace; }
        ReadTrace** slot_{};
        ReadTrace* previous_{};
    };
    // Reads of `owner` made while the returned scope lives are recorded in `trace`. Serial owner reads only.
    [[nodiscard]] TracedReads trace_reads(tactical::PlayerId owner, ReadTrace& trace) const;
    // Moves with every visibility change of this player and every restore: the part of a remembered read's input that
    // no read changes. A trace stays valid only while this and the clock against `through` are unchanged.
    [[nodiscard]] std::uint64_t visibility_revision(tactical::PlayerId owner) const {
        const auto lock = query_lock();
        return shard(owner).visibility_stamp;
    }
    // Production keeps stable perception/producer rows and publishes live motion
    // separately. The atomic binder remains the independent fixture oracle.
    void enable_live_deltas(std::uint64_t perception_period = 300,
        std::shared_ptr<const sim::PartitionExecutor> read_workers = {}) noexcept {
        drop_step_memo();
        bound().live_deltas_ = true; perception_period_ = std::max<std::uint64_t>(1, perception_period);
        read_workers_ = std::move(read_workers);
    }
    // A store that only answers lookups prepares no producer admission rows: no lookup reads them, and they are the
    // costly part of a large galaxy's bind.
    void prepare_lookups_only() noexcept { lookups_only_ = true; }
    // The step memo: a repeated equation read of one player returns the first result while nothing it reads can have
    // changed. Off, every read evaluates (the independent oracle for equality checks).
    void enable_step_memo(bool enabled) noexcept { step_memo_enabled_ = enabled; drop_step_memo(); }
    struct StepMemoWork { std::uint64_t hits{}, stored{}, rejected{}; };
    [[nodiscard]] StepMemoWork step_memo_work() const;
    void set_perception_period(std::uint64_t frames) noexcept {
        const auto period = std::max<std::uint64_t>(1, frames);
        if (period != perception_period_) { perception_period_ = period; bound().last_catalog_slice_.reset(); drop_step_memo(); }
    }
    void set_producer_executor_supplier(std::function<const sim::PartitionExecutor*()> supplier) {
        producer_executor_ = std::move(supplier);
    }
    [[nodiscard]] std::optional<std::uint64_t> state_revision() const noexcept override {
        const auto lock = query_lock();
        std::uint64_t shards{};
        for (const auto& [who, slice] : shards_) { static_cast<void>(who); shards += slice.revision; }
        return *TrackedStateContributor::state_revision() + markup_->revision() + shards;
    }
    [[nodiscard]] std::uint64_t native_record_encodes() const {
        const auto lock = query_lock();
        std::uint64_t total = native_record_encodes_;
        for (const auto& [who, slice] : shards_) { static_cast<void>(who); total += slice.record_encodes; }
        return total;
    }
    // Ordered barrier operation. Queries never retain a mutable session pointer.
    [[nodiscard]] core::Result<void> bind(std::shared_ptr<const galactic::GalacticSnapshot>,
        GalacticConnectivity, const sim::PartitionExecutor&, std::uint64_t synchronized_frame,
        sim::EntityId next_entity_id, bool perception_due = false);
    [[nodiscard]] core::Result<void> bind_publication(std::shared_ptr<const galactic::GalacticSnapshot>,
        std::shared_ptr<const GalacticConnectivity>, const sim::PartitionExecutor&, std::uint64_t synchronized_frame,
        sim::EntityId next_entity_id, bool perception_due = false);
    // Refresh qualified staged planets for a changed native player frontier.
    // Repeated reads of the same immutable publication do no preparation.
    [[nodiscard]] core::Result<void> bind_native_frontier(tactical::PlayerId,
        std::shared_ptr<const galactic::GalacticSnapshot>, const sim::PartitionExecutor&,
        sim::EntityId next_entity_id);
    struct NativeFrontierWork {
        std::uint64_t barrier{}, requests{}, binds{}, sparse_binds{}, prepared_planets{}, prepared_force_planets{}, force_terms{};
    };
    [[nodiscard]] NativeFrontierWork native_frontier_work() const noexcept { return bound().native_frontier_work_; }
    // Independent full-preparation oracle for deterministic work/equality probes.
    void enable_sparse_native_frontiers(bool enabled) noexcept { sparse_native_frontiers_ = enabled; }
    [[nodiscard]] std::shared_ptr<const detail::WorldView> view() const override { return bound().reader_.view(); }
    [[nodiscard]] bool available() const noexcept override { return bound().snapshot_ != nullptr; }
    [[nodiscard]] const std::set<sim::EntityId>& stealth_fleets() const noexcept { return bound().connectivity_->stealth_fleets; }
    [[nodiscard]] std::uint64_t completed_tick() const noexcept override;
    [[nodiscard]] std::uint64_t synchronized_frame() const noexcept { return bound().synchronized_frame_; }
    [[nodiscard]] std::uint64_t observer_input_generation() const noexcept {
        return bound().snapshot_ ? bound().snapshot_->observer_input_generation() : 0;
    }
    // Archived visibility can lag the completed snapshot used to construct a load.
    // Reconcile it on the next ordinary publication, after derived reconstruction.
    [[nodiscard]] bool needs_observation_refresh(std::uint64_t frame) const noexcept {
        return bound().observations_restored_at_ && frame > *bound().observations_restored_at_;
    }
    // Derived B invalidation, independent of unrelated budget/hint cache writes.
    [[nodiscard]] std::uint64_t movement_input_revision() const noexcept {
        const auto lock = query_lock();
        std::uint64_t total = bound().movement_input_revision_;
        for (const auto& [who, slice] : shards_) { static_cast<void>(who); total += slice.movement_revision; }
        return total;
    }
    // A frozen aggregate prefix plus this player's changes; no live foreign shard reads.
    [[nodiscard]] std::uint64_t movement_input_revision(tactical::PlayerId player) const;
    // Parent world remains frozen in a child; the synchronizer clock still advances.
    void set_synchronized_frame(std::uint64_t frame) {
        const auto reads = sequential_reads();
        finish_perception_queries(); bound().synchronized_frame_ = frame;
    }
    [[nodiscard]] std::optional<Real> perception(const Engine&, const Equation&, const Context&, AiRandom&) const override;
    [[nodiscard]] std::optional<Real> perception_read_only(const Engine&, const Equation&, const Context&, AiRandom&) const;
    // The player has an AI player type, so its perception can be asked; and the computer gives its orders from the start.
    [[nodiscard]] bool has_profile(tactical::PlayerId) const;
    [[nodiscard]] bool seated_ai(tactical::PlayerId owner) const { const auto* seat = player(owner); return seat && seat->ai; }
    [[nodiscard]] std::optional<Real> evaluate_read_only(const Engine&, std::string_view, tactical::PlayerId, const Target*) const;
    [[nodiscard]] std::optional<Real> evaluate_read_only(const Engine&, std::string_view, const Context&) const;
    [[nodiscard]] std::optional<Real> reconstruction_enemy_space(const DerivedExecutionRestore&, const Context&) const;
    [[nodiscard]] std::optional<Real> reconstruction_perception(const DerivedExecutionRestore&,
        const Engine&, const Equation&, const Context&, AiRandom&) const;
    // WGA-80/81: uses the selected parent's store immediately, without engine service.
    [[nodiscard]] std::optional<Real> evaluate(const Engine&, std::string_view, tactical::PlayerId,
        const Target*) const;
    [[nodiscard]] std::optional<Real> evaluate(const Engine&, std::string_view, const Context&) const;
    // GOL-17: one lookup of a script's equation, with `owner` as the querying player. Read-only: nothing is remembered.
    // nullopt: unavailable, which includes every value that depends on what this store has observed over a campaign.
    [[nodiscard]] std::optional<Real> script_lookup(tactical::PlayerId owner, std::optional<galactic::PlanetId>,
        const Lookup&, const std::vector<Binding>&) const;
    [[nodiscard]] std::optional<Real> script_event_age(const Context&, std::optional<galactic::PlanetId>, const Lookup&) const;
    using TimelineReader = std::function<core::Result<int>()>;
    void bind_timeline_reader(TimelineReader reader) { timeline_reader_ = std::move(reader); drop_step_memo(); }
    [[nodiscard]] std::optional<Real> evaluate_with_timeline(const Engine&, std::string_view,
        tactical::PlayerId, const Target*, int) const;
    [[nodiscard]] Context goal_context(const PlayerAi&, const Target*) const override;
    // WGA-441: cached enemy raw force plus the non-allied planet's direct
    // defensive structures. Category zero requests the unfiltered total.
    [[nodiscard]] std::optional<Real> target_enemy_force(const Context&, galactic::ProductionDomain,
        std::uint64_t category = 0) const;
    // WGA-515: the owner half of the planet filter; Engine::target_matches adds AI usability.
    [[nodiscard]] bool target_matches(tactical::PlayerId, const std::set<std::string>&, const Target*) const override;
    [[nodiscard]] const std::shared_ptr<const galactic::GalacticSnapshot>& completed_world() const noexcept { return bound().snapshot_; }
    [[nodiscard]] std::vector<Target> targets(const Engine&, const PlayerAi&) const override;
    [[nodiscard]] std::vector<Target> new_targets(const Engine&) const override;
    [[nodiscard]] bool target_alive(const Target&) const override;
    [[nodiscard]] std::string_view goal_mode() const noexcept override { return "GALACTIC"; }
    [[nodiscard]] std::optional<bool> human_controls(tactical::PlayerId id) const override {
        return bound().snapshot_ ? galactic::human_controls(*bound().snapshot_, id) : std::nullopt;
    }
    [[nodiscard]] tactical::TypeId script_type(sim::EntityId, tactical::TypeId shown) const override;
    [[nodiscard]] std::span<const tactical::Player> players() const noexcept override { return players_; }
    [[nodiscard]] const tactical::EconomyRules& economy() const noexcept override { return economy_; }
    [[nodiscard]] const tactical::EconomyView* account(tactical::PlayerId) const override;
    [[nodiscard]] const std::map<sim::EntityId, tactical::PadState>& pads() const noexcept override { return pads_; }
    [[nodiscard]] bool arriving(sim::EntityId) const override;
    [[nodiscard]] bool build_allowed(tactical::PlayerId, sim::EntityId, tactical::TypeId) const override;
    [[nodiscard]] const tactical::BuildOption* build_option(tactical::PlayerId, sim::EntityId, tactical::TypeId) const override;
    [[nodiscard]] tactical::ProductionCounts production_counts(tactical::PlayerId, tactical::TypeId) const override;
    [[nodiscard]] bool construction_allowed(tactical::PlayerId, sim::EntityId) const override { return false; }
    [[nodiscard]] bool constructing_for(sim::EntityId, tactical::PlayerId) const override { return false; }
    [[nodiscard]] sim::EntityId next_entity_id() const noexcept override { return bound().next_id_; }
    [[nodiscard]] std::optional<ReinforcementResult> reinforcement_search_result(tactical::PlayerId, std::uint64_t) const override { return {}; }
    [[nodiscard]] std::span<const tactical::Event> events() const noexcept override { return {}; }
    [[nodiscard]] std::span<const tactical::CombatEvent> combat_events() const noexcept override { return {}; }

    [[nodiscard]] std::optional<galactic::PlanetId> containing_planet(sim::EntityId) const;
    [[nodiscard]] const GalacticExecutionRoute* execution_route(tactical::PlayerId, galactic::PlanetId, galactic::PlanetId) const;
    [[nodiscard]] bool execution_available() const noexcept { return bound().connectivity_->execution_available; }
    // WGA-138/139: derived E publication does not re-copy completed forces,
    // production offers or perception caches, and does not advance gameplay.
    [[nodiscard]] core::Result<void> publish_execution_routes(bool available, std::uint64_t revision,
        std::vector<GalacticExecutionRoute>);
    // WGA-493 project seam; retail publication cadence remains unqualified (#4786).
    [[nodiscard]] core::Result<void> publish_path_coefficients(const sim::PartitionExecutor&, bool force = false);
    [[nodiscard]] std::vector<std::string> take_path_coefficient_diagnostics();
    // The names of the types whose offer was refused for a negative adjusted build time (WGEP-18) since the last take, each once
    // per session. Which ones were already named is not saved, so the names must not reach anything saved or hashed.
    [[nodiscard]] std::vector<std::string> take_refused_offers();
    [[nodiscard]] core::Result<void> publish_execution_route_generations(bool available, std::uint64_t revision,
        std::map<tactical::PlayerId, std::shared_ptr<const std::vector<GalacticExecutionRoute>>>);
    // #7457: a load restores the cache rows saved under the last bound publication, but the world itself starts from the
    // install-time publication. The load adopts the rebuilt publication's revision, so its first bind is not taken for a
    // connectivity change (which drops the connectivity rows, see bind_connectivity). The content still binds at that
    // next bind, and a real change after the load still drops the rows.
    void adopt_restored_connectivity_revision(std::uint64_t revision);
    // nullopt: production-site relation not supplied; false: known nonmember.
    [[nodiscard]] std::optional<bool> goal_reachable(tactical::PlayerId, galactic::PlanetId,
        galactic::PlanetId, std::string_view) const;
    // WGA-226/254/259: the target's retained production-site list in its published breadth-first order, which staging
    // takes the first qualifying entry of. nullopt: relation not supplied.
    [[nodiscard]] std::optional<std::vector<galactic::PlanetId>> goal_sites(tactical::PlayerId, galactic::PlanetId target,
        std::string_view) const;
    // WGA-18 / GS-04: whether the owner has a stage location for a goal on this planet target under the policy: some
    // production site reaches it (SINGLE_HOP_DISCONNECTED stages at the target itself). nullopt: relation not supplied.
    [[nodiscard]] std::optional<bool> goal_target_staged(tactical::PlayerId, galactic::PlanetId, std::string_view) const;
    [[nodiscard]] GalacticPerceptionWork work() const noexcept { return bound().work_; }
    // Ordered owner boundary, between equations: reclaim derived spellings
    // that are no longer referenced by native remembered records.
    void finish_perception_queries() const;
    // Load-time interning of the tokens the equations can read: after it, a read that meets an unknown token
    // keeps it in the reading player's shard, and the shared token tables are never written by a pass.
    void freeze_perception_tokens(const std::vector<const Equation*>&) const;
    [[nodiscard]] std::pair<std::size_t, std::size_t> binding_storage() const {
        const auto lock = query_lock();
        std::pair<std::size_t, std::size_t> total{};
        for (const auto& [who, slice] : shards_) {
            static_cast<void>(who);
            total.first += slice.bindings.size() - 1; total.second += slice.memo_bindings.size() - 1;
        }
        return total;
    }
    [[nodiscard]] std::uint64_t producer_admission_preparations() const noexcept { return bound().admission_preparations_; }
    [[nodiscard]] std::uint64_t producer_demand_offer_checks() const noexcept;
    // Test hook (#8542 step B): 1 checks every shared producer catalog against a whole rebuild, 2 forces sharing (negative control).
    static void set_producer_share_check_for_test(int mode) noexcept;
    [[nodiscard]] static std::pair<std::uint64_t, std::uint64_t> producer_refresh_counts_for_test() noexcept; // shared, rebuilt
    [[nodiscard]] static bool producer_inputs_equal_for_test(const galactic::GalacticSnapshot& now, const galactic::GalacticSnapshot& old) { return producer_inputs_equal(now, old); }
    [[nodiscard]] std::shared_ptr<const galactic_ai::WorldInput> copy_input() const;
    // Copied owning-service input, refreshed at the same completed boundary.
    [[nodiscard]] core::Result<void> bind_economy_runtime(std::shared_ptr<const GalacticEconomyRuntime>) const;
    using EconomySupplier = std::function<core::Result<std::shared_ptr<const GalacticEconomyRuntime>>() >;
    // Copies retained upstream values before an ordinary/read-only query takes
    // the cache lock. Archived reconstruction consumes the explicit publication.
    // The supplier may read owner caches that are not thread-safe: the world
    // calls it on one thread at a time. A partitioned phase that queries
    // perception opens partitioned_reads() instead of calling it per query (#2971).
    void bind_economy_supplier(EconomySupplier supplier) { economy_supplier_ = std::move(supplier); }
    // ADR-009 copied input for one partitioned phase: opened serially by the
    // owner before the fan-out, it refreshes the economy copy once; until it
    // closes, queries read that copy and never call the supplier.
    class PartitionedReads {
    public:
        PartitionedReads(PartitionedReads&& other) noexcept : world_(std::exchange(other.world_, nullptr)) {}
        PartitionedReads& operator=(PartitionedReads&&) = delete;
        ~PartitionedReads() { if (world_) world_->partitioned_reads_.fetch_sub(1, std::memory_order_release); }
    private:
        friend class GalacticWorld;
        explicit PartitionedReads(const GalacticWorld& world) : world_(&world) {}
        const GalacticWorld* world_;
    };
    [[nodiscard]] PartitionedReads partitioned_reads() const;
    [[nodiscard]] GalacticPerceptionState state() const;
    // WGA-65: reduce remembered force expiries under the cache lock, preserving
    // canonical visibility precedence without copying the native state.
    [[nodiscard]] Real force_cache_deadline(tactical::PlayerId, std::uint32_t logical_fps, bool fog) const;
    [[nodiscard]] std::shared_ptr<GalacticMarkup> markup() const noexcept { return markup_; }
    [[nodiscard]] std::optional<galactic::PlanetId> markup_stage(tactical::PlayerId,
        galactic::PlanetId, std::string_view policy) const;
    [[nodiscard]] core::Result<void> restore(GalacticPerceptionState);
    // WGA-195: versioned component owned by this retained perception store.
    [[nodiscard]] core::Result<galactic_ai::NativeState> capture() const override;
    [[nodiscard]] core::Result<std::string> record_sync_hash(bool cold = false) const override;
    [[nodiscard]] std::size_t record_byte_upper_bound() const noexcept override;
    [[nodiscard]] core::Result<void> restore(const galactic_ai::NativeState&) override;
    [[nodiscard]] core::Result<std::string> state_hash() const override;
    // WGA-62: first hint insertion wins; callers validate the authored hint vocabulary.
    [[nodiscard]] bool insert_hint(GalacticHint);
    void set_story_flag(tactical::PlayerId, galactic::PlanetId, std::string);
    [[nodiscard]] bool check_story_flag(tactical::PlayerId, galactic::PlanetId, std::string_view, bool clear);
    // WGA-65: refresh existing bindings on gain AND loss, before recording hidden.
    void visibility_changed(tactical::PlayerId, galactic::PlanetId, bool visible, std::uint32_t mask = 0);
    void space_conflict_ended(galactic::PlanetId, std::uint64_t synchronized_frame);
    void ground_conflict_ended(galactic::PlanetId, std::uint64_t synchronized_frame);
    // WGA-517: a conflict started; the defending and invading players' evaluators keep the frame.
    void conflict_began(tactical::PlayerId defender, tactical::PlayerId invader, bool ground, std::uint64_t synchronized_frame);
    // WGA-513: the planet's owner changed at this synchronized frame.
    void planet_converted(galactic::PlanetId, std::uint64_t synchronized_frame);

    void memory_inventory(diagnostics::GcMemory&) const;

private:
    PhaseSavepoint::Saved* phase_{};
    bool phase_abandoned_{}, phase_rebuilding_{};
    void retain_phase_row(tactical::PlayerId, std::uint32_t, std::size_t) const;
    void note_phase_shard(tactical::PlayerId) const;
    void retain_path_graph(tactical::PlayerId, std::size_t);
    void retain_all_path_graphs();
    [[nodiscard]] core::Result<void> bind_publication_impl(std::shared_ptr<const galactic::GalacticSnapshot>,
        std::shared_ptr<const GalacticConnectivity>, const sim::PartitionExecutor&, std::uint64_t,
        sim::EntityId, bool perception_due, bool native_sparse);
    bool sparse_native_frontiers_{true};
    bool lookups_only_{};
    std::shared_ptr<GalacticMarkup> markup_;
    struct Evaluator;
    struct Shard;
    [[nodiscard]] bool refresh_economy_runtime() const;
    [[nodiscard]] std::optional<Real> step_read(const Engine&, const Equation&, const Context&, AiRandom&) const;
    // Every change of what an equation can read that no pointer in StepStamp shows calls this.
    void drop_step_memo() const noexcept { step_memo_epoch_.fetch_add(1, std::memory_order_relaxed); }
    // The ordered publication also lets go of what the players' stamps pinned.
    void release_step_memos() const noexcept {
        for (auto& [who, slice] : shards_) { static_cast<void>(who); slice.step_memo.values.clear(); slice.step_memo.stamp = {}; }
    }
    mutable std::atomic<std::uint64_t> step_memo_epoch_{};
    bool step_memo_enabled_{true};
    // What the memoized results were read from. The publications are pinned: a freed one's address can return.
    struct StepStamp {
        const BoundState* state{};
        std::uint64_t frame{}, epoch{}, markup{};
        std::shared_ptr<const galactic::GalacticSnapshot> snapshot;
        std::shared_ptr<const GalacticConnectivity> connectivity;
        std::shared_ptr<const GalacticEconomyRuntime> economy;
        friend bool operator==(const StepStamp&, const StepStamp&) = default;
    };
    [[nodiscard]] StepStamp step_stamp() const;
    // Everything the caller passes in: the equation, the other players of the context, the target and the random seed.
    struct StepKey {
        const Equation* equation{};
        std::optional<tactical::PlayerId> enemy{}, human{};
        std::optional<sim::EntityId> target{};
        std::uint32_t seed{};
        friend bool operator<(const StepKey& a, const StepKey& b) {
            return std::tie(a.equation, a.enemy, a.human, a.target, a.seed) < std::tie(b.equation, b.enemy, b.human, b.target, b.seed);
        }
    };
    struct StepValue { Real value{}; bool reads_markup{}; };
    // Process-local, never saved or hashed. One per player, so no result crosses factions.
    struct StepMemo {
        StepStamp stamp;
        std::map<StepKey, StepValue> values;
        StepMemoWork work;
    };
    struct PlanetRow {
        galactic::Planet planet;
        GalacticPlanetFacts facts;
        const galactic::PlanetProduction* production{}; // immutable retained snapshot owns it
        std::uint64_t routes{}, active_routes{};
        std::optional<Real> income;
        struct Force { tactical::PlayerId owner{}; std::uint64_t categories{}; Real power{}; };
        std::vector<Force> space, ground, starbase;
        struct Unit { tactical::PlayerId owner{}; tactical::TypeId type{}; };
        std::vector<Unit> space_units, ground_units;
        std::vector<tactical::PlayerId> space_presence, ground_presence;
        struct Nearby { galactic::PlanetId planet{}; Real distance{}; bool trade_route{}; };
        std::vector<Nearby> nearby;
        std::uint64_t neighbourhood_pairs{};
        bool forces_available{true};
        bool ground_units_available{true};
    };
    [[nodiscard]] const PlanetRow* planet(galactic::PlanetId) const;
    [[nodiscard]] const GalacticPlayerFacts* player(tactical::PlayerId) const;
    // The human flag the equations read: who controls the faction in the bound world, else the setup's seat.
    [[nodiscard]] bool human(const GalacticPlayerFacts& who) const { return human_controls(who.player).value_or(who.human); }
    [[nodiscard]] bool allied(tactical::PlayerId, tactical::PlayerId) const;
    [[nodiscard]] tactical::PlayerId perceived_owner(tactical::PlayerId, const PlanetRow&) const;
    enum class ReadMode { ordinary, read_only, archived };
    [[nodiscard]] std::optional<Real> lookup(const Context&, const Lookup&, const std::vector<Binding>&, ReadMode mode = ReadMode::ordinary) const;
    [[nodiscard]] std::optional<Real> uncached(const GalacticQueryKey&, ReadMode mode = ReadMode::ordinary) const;
    [[nodiscard]] std::optional<Real> read(const GalacticCacheKey&, ReadMode mode = ReadMode::ordinary) const;
    [[nodiscard]] std::optional<Real> read(const GalacticQueryKey&, ReadMode mode = ReadMode::ordinary) const;
    [[nodiscard]] std::optional<Real> force_token(const GalacticQueryKey&, ReadMode mode = ReadMode::ordinary) const;
    [[nodiscard]] std::optional<Real> player_economy_token(const GalacticQueryKey&, tactical::PlayerId,
        std::string_view, ReadMode) const;
    [[nodiscard]] std::optional<Real> target_economy_token(const GalacticQueryKey&, std::string_view) const;
    [[nodiscard]] std::optional<Real> corruption_total_token(const GalacticQueryKey&, std::string_view, ReadMode) const;
    [[nodiscard]] core::Result<void> prepare_economy_tokens(const sim::PartitionExecutor&);
    // Called only after bind proves every nonqueue/noncredit input unchanged.
    [[nodiscard]] core::Result<void> refresh_economy_queues(const sim::PartitionExecutor&, bool queues_changed);
    [[nodiscard]] std::optional<Real> budget_fraction(const GalacticQueryKey&, tactical::PlayerId) const;
    [[nodiscard]] std::optional<Real> budget_allocation(const GalacticQueryKey&, tactical::PlayerId) const;
    [[nodiscard]] core::Result<void> prepare_forces(std::vector<PlanetRow>&,
        const galactic::GalacticSnapshot&, const GalacticConnectivity&, const sim::PartitionExecutor&,
        bool retained_nearby = false) const;
    void bind_connectivity(std::shared_ptr<const GalacticConnectivity>);
    [[nodiscard]] GalacticInternedValue* cached_value(const GalacticInternedKey&) const;
    // A restored key is interned while the world is serial, so its tokens enter the shared table.
    [[nodiscard]] GalacticInternedKey intern_restored_key(const GalacticCacheKey&) const;
    [[nodiscard]] GalacticInternedKey memo_key(const GalacticQueryKey& key) const {
        return {key.player, key.enemy, key.human, key.planet, key.token, intern_bindings(key.player, key.bindings, true)};
    }
    [[nodiscard]] GalacticQueryKey query_key(const GalacticInternedKey&) const;
    [[nodiscard]] static GalacticCacheKey copy_key(const GalacticQueryKey& key) {
        return {key.player, key.enemy, key.human, key.planet, key.tokens, key.bindings};
    }
    [[nodiscard]] GalacticCacheKey expand_key(const GalacticInternedKey&) const;
    [[nodiscard]] std::uint64_t intern_token(Shard&, const std::vector<std::string>&,
        std::shared_ptr<const PerceptionToken> compiled = {}) const;
    [[nodiscard]] std::uint64_t intern_shared_token(const std::vector<std::string>&,
        std::shared_ptr<const PerceptionToken> compiled = {}) const;
    [[nodiscard]] std::optional<GalacticBindingId> find_bindings(tactical::PlayerId, const std::vector<Binding>&) const;
    [[nodiscard]] GalacticBindingId intern_bindings(tactical::PlayerId, const std::vector<Binding>&, bool memo = false) const;
    void index_cache(Shard&) const;
    void rebuild_row_index(Shard&) const;
    [[nodiscard]] std::unique_lock<std::recursive_mutex> query_lock() const {
        std::unique_lock<std::recursive_mutex> lock(query_mutex_, std::defer_lock);
        if (active_world_ != this && active_player_world_ != this) {
            gc_profile::Scope wait_scope(gc_profile::Phase::perception_lock_wait);
            // Published before dispatching any owned phase, including child
            // work: a foreign query must fail before waiting for its owner.
            if (owner_reads_.load(std::memory_order_acquire) != 0) {
                if (player_reads_.load(std::memory_order_acquire) != 0)
                    throw std::logic_error("parent perception query during galactic player scope");
                // A nested scope for another world changes TLS, but the same
                // thread can still own this recursive mutex. Never wait here.
                if (!lock.try_lock())
                    throw std::logic_error("parent perception query during galactic owner scope");
            } else lock.lock();
            // A player scope may have announced itself while this query waited on the admission gate.
            if (player_reads_.load(std::memory_order_acquire) != 0)
                throw std::logic_error("parent perception query during galactic player scope");
        }
        return lock;
    }
    static thread_local const GalacticWorld* active_world_;
    static thread_local const GalacticWorld* active_player_world_;
    static thread_local tactical::PlayerId active_player_;
    [[nodiscard]] GalacticVisibility* visibility(tactical::PlayerId, galactic::PlanetId, std::uint32_t mask = 0, bool publish = true) const;
    GalacticPerceptionSetup setup_;
    GalacticTypeNames type_names_; // derived from setup_.types after the constructor's sort
    // Immutable first-match lookup, derived before sorting identity metadata.
    std::map<std::string, std::map<std::uint32_t, tactical::TypeId>, std::less<>> next_technology_types_;
    std::vector<ReaderTypeTraits> type_traits_;
    std::vector<ReaderTeam> teams_;
    std::vector<tactical::Player> players_;
    struct BuildRow { tactical::PlayerId player{}; sim::EntityId producer{}; tactical::BuildOption option; galactic_ai::ProducerInput input; };
    struct PreparedProducerOffers;
    [[nodiscard]] core::Result<void> prepare_catalog_slice(const sim::PartitionExecutor&, std::uint64_t);
    // inputs_unchanged: the caller proved the income inputs and planets equal to the retained catalog's source. Without it the refresh proves
    // the job inputs equal by value itself (producer_inputs_equal).
    [[nodiscard]] core::Result<void> refresh_live_producers(
        std::shared_ptr<const galactic::GalacticSnapshot>, sim::EntityId, std::size_t, bool inputs_unchanged = false);
    [[nodiscard]] core::Result<std::shared_ptr<PreparedProducerOffers>> build_producer_offers(
        std::shared_ptr<const galactic::GalacticSnapshot>, sim::EntityId, std::size_t, bool inputs_unchanged, bool value_proof, bool force_share);
    [[nodiscard]] static bool producer_inputs_equal(const galactic::GalacticSnapshot&, const galactic::GalacticSnapshot&);
    [[nodiscard]] static const char* producer_offers_difference(const PreparedProducerOffers&, const PreparedProducerOffers&); // null when equal
    static std::atomic<int> producer_share_check_;
    static std::atomic<std::uint64_t> producer_refresh_shared_, producer_refresh_rebuilt_;
    [[nodiscard]] galactic_ai::ProducerInputs::Query producer_query() const;
    [[nodiscard]] static core::Result<std::vector<galactic_ai::ProducerInput>> read_producers(
        const PreparedProducerOffers&, std::uint32_t logical_fps, tactical::PlayerId,
        galactic::PlanetId, std::span<const galactic::TypeId>, bool first_allowed, const sim::PartitionExecutor&);
    std::uint64_t perception_period_{300};
    struct PathCoefficientMemo {
        std::array<PathCoefficientInput, 2> inputs;
        std::array<std::map<galactic::PlanetId, Real>, 2> values;
    };
    std::map<tactical::PlayerId, PathCoefficientMemo> path_coefficients_; // derived; rebuilt at initialization/load
    std::vector<std::string> path_coefficient_diagnostics_;
    // Offers are prepared on worker threads; each refused type is named once per session. Never saved or hashed.
    struct RefusedOffers { std::mutex mutex; std::set<tactical::TypeId> seen, pending; };
    std::shared_ptr<RefusedOffers> refused_offers_ = std::make_shared<RefusedOffers>();
    [[nodiscard]] static core::Result<std::uint64_t> offer_frames(const galactic::ProductionOffer&, RefusedOffers&);
    std::shared_ptr<const sim::PartitionExecutor> read_workers_;
    std::function<const sim::PartitionExecutor*()> producer_executor_;
    tactical::EconomyRules economy_;
    std::map<sim::EntityId, tactical::PadState> pads_;
    struct EconomyPlanet {
        galactic::PlanetId planet{};
        tactical::PlayerId owner{};
        std::int64_t ground{}, space{};
        std::optional<Real> maximum_ground, maximum_space;
        bool production_available{};
        std::map<tactical::TypeId, std::int64_t> structures, queued;
        tactical::TypeId ground_head{};
    };
    struct EconomyPlayer {
        std::map<tactical::TypeId, std::int64_t> owned, queued;
        std::vector<PlanetRow::Force> space, ground;
        bool force_available{true};
        std::optional<Real> maintenance;
    };
    EconomySupplier economy_supplier_;
    TimelineReader timeline_reader_;
    // Derived physical inputs belong to a frontier; canonical remembered values remain in the player shards.
    struct BoundState {
        std::shared_ptr<const galactic::GalacticSnapshot> snapshot_;
        // PlanetRow's production pointers belong to this retained physical publication.
        std::shared_ptr<const galactic::GalacticSnapshot> bound_source_;
        bool live_deltas_{};
        // S3a: structural index and published world view for this physical frontier.
        AiWorldReader reader_;
        std::vector<PlanetRow> planets_;
        std::vector<tactical::EconomyView> accounts_;
        std::vector<BuildRow> builds_;
        std::shared_ptr<const PreparedProducerOffers> prepared_producer_offers_;
        std::optional<std::uint64_t> last_catalog_slice_;
        mutable std::map<std::tuple<tactical::PlayerId, sim::EntityId, tactical::TypeId>, tactical::BuildOption> build_options_;
        std::uint64_t admission_preparations_{};
        std::shared_ptr<const galactic_ai::WorldInput> input_;
        std::shared_ptr<const GalacticConnectivity> connectivity_{std::make_shared<const GalacticConnectivity>()};
        // Republished routes share goal-reach rows; only bind_connectivity rebuilds their index.
        std::shared_ptr<const GalacticGoalReachIndex> goal_reach_index_{std::make_shared<const GalacticGoalReachIndex>()};
        GalacticPerceptionWork work_;
        std::vector<EconomyPlanet> economy_planets_;
        std::map<tactical::PlayerId, EconomyPlayer> economy_players_;
        std::shared_ptr<const galactic::EconomyInputGeneration> economy_generation_;
        mutable std::shared_ptr<const GalacticEconomyRuntime> economy_runtime_;
        std::uint64_t economy_rebuilds_{};
        sim::EntityId next_id_{1};
        std::uint64_t synchronized_frame_{};
        NativeFrontierWork native_frontier_work_;
        tactical::PlayerId native_frontier_player_{};
        mutable std::uint64_t movement_input_revision_{};
        std::optional<std::uint64_t> observations_restored_at_;
    };
    BoundState bound_state_;
    std::map<tactical::PlayerId, BoundState> player_frontiers_;
    std::vector<tactical::PlayerId> prepared_frontier_players_;
    static thread_local const GalacticWorld* frontier_world_;
    static thread_local BoundState* active_frontier_;
    [[nodiscard]] BoundState& bound() noexcept { return frontier_world_ == this ? *active_frontier_ : bound_state_; }
    [[nodiscard]] const BoundState& bound() const noexcept { return frontier_world_ == this ? *active_frontier_ : bound_state_; }
    struct PlayerEconomyMemo {
        std::map<GalacticInternedKey, std::optional<Real>> queries{};
        std::optional<Real> expiry{};
        std::optional<std::uint64_t> frame{};
    };
    [[nodiscard]] PlayerEconomyMemo& economy_memo(const GalacticQueryKey&, ReadMode, PlayerEconomyMemo& scratch) const;
    // Open PartitionedReads scopes, and whether their one refresh succeeded.
    mutable std::atomic<std::uint32_t> partitioned_reads_{};
    mutable bool partitioned_refresh_ok_{};
    mutable std::recursive_mutex query_mutex_;
    mutable std::atomic<std::uint32_t> owner_reads_{};
    mutable std::atomic<std::uint32_t> legacy_owner_reads_{};
    mutable std::atomic<std::uint32_t> player_reads_{};
    void update_record(tactical::PlayerId, std::uint32_t kind, std::size_t index) const;
    // Rebuilds every shard's record slice from its rows; the digest of all slices is records_digest().
    void rebuild_records() const;
    [[nodiscard]] std::string records_digest(bool cold) const;
    mutable bool records_ready_{};
    mutable std::uint64_t native_record_encodes_{};
    // S9a: perception storage is sharded by the evaluating player. A shard owns that player's remembered values,
    // the spellings they intern, the open-addressed index over them, the player's visibility, story-flag and hint
    // rows, the per-frame aggregate memo and the player's slice of the record digest. A decision pass writes only
    // its own player's shard. The layout is invisible in bytes: every export sorts by the canonical keys and the
    // record digest sums per player and ignores slots.
    struct Shard {
        // Shards are pre-created at load; the mutex stays with its owner through derived row copies.
        std::shared_ptr<std::recursive_mutex> query_mutex{std::make_shared<std::recursive_mutex>()};
        std::vector<GalacticInternedValue> cache;
        // Empty slots are zero; populated slots contain record position + 1.
        std::vector<std::size_t> cache_index;
        // Nested force/economy reads may intern more bindings while borrowing one.
        std::deque<std::vector<Binding>> bindings{{}};
        std::map<std::uint64_t, std::vector<std::uint64_t>> binding_ids;
        std::deque<std::vector<Binding>> memo_bindings{{}};
        std::map<std::uint64_t, std::vector<std::uint64_t>> memo_binding_ids;
        std::optional<std::uint64_t> memo_bindings_frame;
        PlayerEconomyMemo economy;
        std::vector<GalacticVisibility> visibility;
        std::vector<GalacticStoryFlag> flags;
        std::vector<GalacticHint> hints;
        std::vector<GalacticPlanetStamp> space_conflicts;
        std::vector<GalacticPlanetStamp> conversions;
        std::vector<GalacticPlanetStamp> ground_conflicts;
        std::vector<GalacticRoleStamp> conflict_roles;
        std::map<std::tuple<tactical::PlayerId, galactic::PlanetId, std::uint32_t>, std::size_t> visibility_index;
        // Tokens first interned during a pass: the shared table below is only written while the world is loaded.
        std::map<std::vector<std::string>, std::uint64_t> late_token_ids;
        std::map<std::uint64_t, std::shared_ptr<const PerceptionToken>> late_tokens;
        core::RecordDigest records;
        std::uint64_t revision{}, movement_revision{}, movement_read_base{}, record_encodes{};
        std::uint64_t writes{}; // moves with every saved row this shard adds or changes
        StepMemo step_memo;
        bool refreshing_visibility{};
        ReadTrace* trace{}; // set only while a serial owner pass records its reads (trace_reads)
        // Positions in `cache` of the rows the deadline scan (force_rows) and the connectivity drop (first_connected)
        // look at, so neither walks every remembered row. Rebuilt on demand when `index_dirty`.
        std::vector<std::uint32_t> force_rows;
        std::size_t first_connected{std::numeric_limits<std::size_t>::max()};
        bool index_dirty{true};
        std::uint64_t visibility_stamp{}; // moves with each visibility_changed of this player and each restore
    };
    mutable std::map<tactical::PlayerId, Shard> shards_;
    [[nodiscard]] Shard& shard(tactical::PlayerId) const;
    [[nodiscard]] core::RecordDigest rebuild_shard_records(const Shard&) const;
    void stamp_planet(std::vector<GalacticPlanetStamp> Shard::*, std::uint32_t kind, galactic::PlanetId, std::uint64_t frame);
    // Written while the world loads (equation tokens, internal literals, restored rows); a read that meets an
    // unknown token keeps it in the reading player's shard instead.
    mutable std::map<std::vector<std::string>, std::uint64_t> token_ids_;
    mutable std::map<std::uint64_t, std::shared_ptr<const PerceptionToken>> tokens_;
    [[nodiscard]] const PerceptionToken& token_of(const Shard&, std::uint64_t) const;
    void clear_economy_memos() const noexcept {
        for (auto& [who, slice] : shards_) { static_cast<void>(who); slice.economy = {}; }
    }
};

// Child context is supplied by the real campaign owner; no inference from a tactical target.
struct GalacticParentContext {
    const Engine* manager{};
    const GalacticWorld* world{};
    galactic::PlanetId conflict_planet{};
    bool campaign_child{};
    std::shared_ptr<const campaign::ModeTimelineSnapshot> timeline{};
    std::optional<int> timeline_value{}; // copied fixed-mode reader value, no allocation
};
[[nodiscard]] GalacticContextAnswer evaluate_in_galactic_context(const GalacticParentContext&,
    std::string_view equation, tactical::PlayerId player);

class GalacticFindTargetQueries final : public FindTargetQueries {
public:
    GalacticFindTargetQueries(const Engine& galactic_manager, const GalacticWorld& world,
        const Engine* current = nullptr, std::shared_ptr<const FindTargetQueries> current_queries = {},
        galactic_ai::Mode current_mode = galactic_ai::Mode::space)
        : galactic_(galactic_manager), world_(world), current_(current ? current : &galactic_manager),
          current_queries_(std::move(current_queries)), current_mode_(current_mode) {}
    [[nodiscard]] const Engine* manager(FindTargetManager) const override;
    [[nodiscard]] const Target* source_target(const Engine&, sim::EntityId) const override;
    [[nodiscard]] std::optional<FindTargetPath> execution_path(const Engine&, tactical::PlayerId,
        const Target&, const Target&) const override;
private:
    const Engine& galactic_;
    const GalacticWorld& world_;
    const Engine* current_{};
    std::shared_ptr<const FindTargetQueries> current_queries_;
    galactic_ai::Mode current_mode_{};
};

class GalacticQueries final : public galactic_ai::Queries {
public:
    GalacticQueries(Engine& manager, const GalacticWorld& world) : manager_(manager), world_(world) {}
    [[nodiscard]] std::shared_ptr<const galactic_ai::WorldInput> copy_world() const override { return world_.copy_input(); }
    [[nodiscard]] core::Result<Real> equation(std::string_view, const galactic_ai::QueryContext&) const override;
    [[nodiscard]] std::optional<galactic::PlanetId> containing_planet(sim::EntityId id) const override { return world_.containing_planet(id); }
private:
    Engine& manager_;
    const GalacticWorld& world_;
};
} // namespace eawr::script::foc::ai
