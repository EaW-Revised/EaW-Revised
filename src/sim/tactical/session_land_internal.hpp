#pragma once

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/content.hpp"
#include "session_types.hpp"

#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace eawr::sim::tactical {

// Existing bodies and positions chosen by open-ground searches retain their full clearance.
class LandSpawnFilter final : public LandPlacementFilter {
public:
    struct Body { math::Vec2 position; math::Fixed radius; };
    std::vector<Body> bodies;
    math::Fixed radius;
    static bool overlaps(const Body& a, const Body& b) {
        math::Vec2 delta;
        math::Fixed distance, sum;
        return !math::try_subtract(a.position.x, b.position.x, delta.x)
            || !math::try_subtract(a.position.y, b.position.y, delta.y)
            || !math::try_length(delta, distance) || !math::try_add(a.radius, b.radius, sum)
            || distance < sum;
    }
    bool rejects(const math::Vec2 position) const override {
        for (const auto& body : bodies)
            if (overlaps({position, radius}, body)) return true;
        return false;
    }
};

} // namespace eawr::sim::tactical

namespace eawr::sim::tactical::session_detail {

// Remake work policy, independent of machine speed and the retail graph's units.
inline constexpr std::uint64_t land_session_path_budget = 4096;
inline constexpr std::uint64_t land_session_path_slice = 256;

struct LandCombatState {
    std::map<EntityId, std::pair<EntityId, std::uint64_t>> targets;
};

// G-04..07: the command and physical roster of one entrant (a squad container or a lone object). The garrison service
// (session_land_garrison.cpp) owns these records. While the entrant walks in (moving, fading) it is an ordinary live squad;
// once inside it is neither live nor in movement: its squad record and live rows are kept here (`detached`, `hidden`) and its
// members are nested on the host as carried objects. Section 16 of the land state archives the records.
enum class LandGarrisonPhase : std::uint8_t { moving, fading, inside, waiting_exit };
inline constexpr std::uint32_t land_garrison_fade_frames = 2; // LG-FADE: the fixed frames the 0.03 s smoothing implies
struct LandGarrisonEntry {
    EntityId entrant{}, host{};
    TypeId host_type{};
    std::uint32_t bone{};
    std::uint32_t value{1};       // the entrant's slot cost (Garrison_Value), fixed at admission
    LandGarrisonPhase phase{LandGarrisonPhase::moving};
    bool destroy_with_host{};     // a hovering host takes its occupants down with it (G-09)
    std::uint32_t fade_frames{};  // fading: frames left
    math::Vec2 host_position{};   // last known host pose while inside: a dead host leaves no live row (G-09)
    math::Fixed host_facing{};    // turns
    LandPathRequest request;      // the entrant squad's path request, restored on exit
    std::pair<EntityId, std::uint64_t> target{}; // its held combat target and next scan frame
    std::optional<LandMovement::DetachedSquad> detached;
    std::vector<LiveUnit> hidden; // the squad wrapper and its members, ascending id
};

// LMF-09: the centre route and surviving slots remain until their members finish or receive other orders.
struct LandWalkingMember {
    LandFormationSlot slot;
    std::vector<std::uint32_t> centre_segments;
    std::uint32_t current_segment{};
    friend bool operator==(const LandWalkingMember&, const LandWalkingMember&) = default;
};
struct LandWalkingFormation {
    LandPath centre;
    std::vector<LandWalkingMember> slots;
    friend bool operator==(const LandWalkingFormation&, const LandWalkingFormation&) = default;
};
struct LandFormationScratch {
    std::vector<std::size_t> indices;
    std::vector<math::Fixed> deviations;
    std::vector<std::uint32_t> segments;
    std::vector<LandFormationObservation> observations;
    std::vector<std::pair<std::size_t, math::Fixed>> speeds;
    std::vector<EntityId> finished;
    bool valid{true};
};

// WLAB-16, WLAB-17, WLAB-19 (#3239): what a land ability keeps on a unit between ticks. A record exists only while it differs from
// the default (primary locomotor, stowed, no jump pending, first projectile type), so a battle that never uses these abilities saves none.
struct LandAbilityMotion {
    std::uint8_t locomotor{};      // 0 the primary locomotor, 1 the secondary one (JET_PACK on a type that uses several)
    std::uint8_t deploy{};         // 0 stowed, 1 deployed (DEPLOY on)
    std::uint8_t jump_phase{};     // WLAB-16 (#7084): 0 none, 1 waiting for the lift-off, 2 flying to the landing point, 3 coming down
    math::Vec3 jump_point{};       // the point the jump was ordered to (kept only while phase 1)
    std::uint8_t projectile{};     // 0 the first projectile type, 1 the second (SWAP_WEAPONS, the permanent swap; WLAB-19, WLAB-71)
    std::uint32_t jump_frames{};   // phase 1: the frames waited since the order
    math::Fixed jump_speed{};      // phase 2: the planar speed, units per second
    math::Vec3 jump_position{};    // phases 2 and 3: the flying body's position (the movement body already stands at the landing point)
    [[nodiscard]] bool idle() const noexcept { return locomotor == 0 && deploy == 0 && jump_phase == 0 && projectile == 0; }
    friend bool operator==(const LandAbilityMotion&, const LandAbilityMotion&) = default;
};

// LR5-05..18 (#6219): where a landing transport is in its handler. Waiting is the hidden, damage-immune proxy before the delay and
// the overlap gate pass; landing is the descent clip; unloading holds and creates one group per hold; departing is the takeoff.
enum class LandLandingPhase : std::uint8_t { waiting = 0, landing = 1, unloading = 2, departing = 3 };

// LC-51 (#5894), LR5-19 (#6219): a bought company's landing transport. The transport has no roster entry: it is damage-immune and
// untargetable (LR5-05; an authored targetable variant is LR-TRANSPORT-TARGET, #9332), so its state is this record. `phase_frame` is the frame the current phase began (waiting: the creation
// frame, the retained waiting start). The unload timer expires at `hold_until`. The `next_group` cursor counts successful
// deployments. The `deployed` list holds the objects still locked pending completion, in ascending order.
struct LandLanding {
    std::uint64_t sequence{};      // per-session landing number, strictly increasing
    PlayerId owner{};
    TypeId company{};
    math::Vec3 position{};         // the landing point, on the plane
    math::Fixed yaw{};             // degrees: the owner's reinforcement facing
    std::uint64_t created_frame{};
    std::uint64_t pool_token{};    // the pool entry the company was bought as
    SeatId seat{};                 // the issuing seat, preferred controller of the landed objects
    bool garrison{};               // LC-105 (G-14): a pending free-garrison entry was used; the landed objects join the free garrison
    std::uint8_t phase{};          // LandLandingPhase
    std::uint64_t phase_frame{};
    std::uint64_t hold_until{};
    std::uint32_t next_group{};
    std::vector<EntityId> deployed;
    [[nodiscard]] LandLandingPhase phase_of() const noexcept { return static_cast<LandLandingPhase>(phase); }
    friend bool operator==(const LandLanding&, const LandLanding&) = default;
};

// LR5-11/15: each call starts at the next authored entry. The range begins just past the consumed
// prefix even if placement or casualties left gaps. An empty range means the next call finalizes the landing.
struct LandUnloadRange { std::size_t begin, end; };

[[nodiscard]] inline std::optional<LandUnloadRange> land_unload_range(const units::LandCompany& company,
                                                                     std::uint32_t completed) noexcept {
    const auto count = company.members.size();
    if (count > std::numeric_limits<std::uint32_t>::max() || company.max_squad_size == 0U) return std::nullopt;
    const std::size_t capacity = company.max_squad_size.value_or(static_cast<std::uint32_t>(count));
    std::size_t begin = 0;
    while (begin < count) {
        const auto width = company.members[begin].create_team ? std::min(count - begin, capacity) : 1U;
        if (completed == 0) return LandUnloadRange{begin, begin + width};
        begin += width;
        --completed;
    }
    if (completed != 0) return std::nullopt;
    return LandUnloadRange{count, count};
}

// LR5-09/18: an animation clip's length in logical frames, ceil(frames x 30 / fps); 0 when the clip is absent (the phase is skipped).
[[nodiscard]] inline std::uint32_t land_clip_frames(const std::uint32_t frames, const math::Fixed rate) noexcept {
    if (frames == 0 || rate.raw() <= 0) return 0;
    const std::int64_t clamped = std::min<std::uint32_t>(frames, 1U << 20);
    const std::int64_t numerator = clamped * logical_frames_per_second * math::Fixed::scale;
    const std::int64_t value = (numerator + rate.raw() - 1) / rate.raw();
    return static_cast<std::uint32_t>(std::min<std::int64_t>(value, 1 << 24));
}
// The clip length of the phase that plays one: landing and departing; 0 for the others.
[[nodiscard]] inline std::uint32_t land_phase_frames(const LandCompanyBinding& binding, const LandLandingPhase phase) noexcept {
    const auto& data = binding.company.landing;
    if (!data.present) return 0;
    if (phase == LandLandingPhase::landing) return land_clip_frames(data.landing_clip_frames, data.landing_clip_fps);
    if (phase == LandLandingPhase::departing) return land_clip_frames(data.takeoff_clip_frames, data.takeoff_clip_fps);
    return 0;
}

// WBP-13/19: neither an unfinished link nor its replacement permits pack-up.
[[nodiscard]] inline bool builder_has_child(const std::map<EntityId, PadState>& sites, const EntityId member) {
    const auto site = sites.find(member);
    return site != sites.end() && (site->second.under_construction || site->second.constructed);
}

// Derived, never archived. Movement advances before the roster changes. Until publication
// (including a failed step), public queries still use the old live census.
struct LandProductionIndex {
    using Key = std::pair<PlayerId, TypeId>;
    std::map<Key, std::int64_t> counts;
    std::uint64_t change_tick{};
    std::map<Key, std::int64_t> changes;

    void remove(const Key key) {
        if (--counts.at(key) == 0) counts.erase(key);
    }
    void change(const Key key, const bool add, const std::uint64_t tick) {
        if (change_tick != tick) {
            changes.clear();
            change_tick = tick;
        }
        if (add) ++counts[key];
        else remove(key);
        auto& delta = changes[key];
        delta += add ? 1 : -1;
        if (delta == 0) changes.erase(key);
    }
    [[nodiscard]] std::uint64_t count(const Key key, const bool committed, const std::uint64_t completed) const {
        const auto found = counts.find(key);
        auto total = found == counts.end() ? 0 : found->second;
        if (committed && completed < change_tick) {
            const auto delta = changes.find(key);
            if (delta != changes.end()) total -= delta->second;
        }
        return static_cast<std::uint64_t>(total);
    }
};

// One correction per ownership slot, shared by live and resident pairs. Keep the
// published value until the live census commits, even across a failed step.
struct LandDirectCount {
    std::uint64_t current{}, prior{}, publish_tick{};
    void stage(const std::uint64_t completed) {
        if (publish_tick <= completed) {
            prior = current;
            publish_tick = completed + 1;
        }
    }
    [[nodiscard]] std::uint64_t count(bool committed, std::uint64_t completed) const {
        return committed && completed < publish_tick ? prior : current;
    }
};

// Keep the type/owner pair interface for movement and combat. Only a verified
// command object carries a slot, so losing its last member can retire it once.
struct LandObjectBinding {
    TypeId first;
    PlayerId second;
    static constexpr auto no_slot = std::numeric_limits<std::size_t>::max();
    std::size_t direct_slot{no_slot};
    explicit LandObjectBinding(std::pair<TypeId, PlayerId> key) : first(key.first), second(key.second) {}
};

// LC-71: a transfer nominates one player. Eligibility to register is a separate expiry test.
struct LandDominationHold {
    PlayerId player{};
    std::int64_t remaining{};
    friend bool operator==(const LandDominationHold&, const LandDominationHold&) = default;
};

[[nodiscard]] bool domination_control(const VictoryRules& rules, std::span<const SnapshotPlayer> players,
    std::span<const StarbaseEntry> points, PlayerId player, EntityId switching = invalid_entity_id);
void domination_transfer(std::optional<LandDominationHold>& hold, const VictoryRules& rules,
    std::span<const SnapshotPlayer> players, std::span<const StarbaseEntry> points, StarbaseEntry transfer,
    std::optional<std::int64_t> services);
[[nodiscard]] std::optional<PlayerId> service_domination(std::optional<LandDominationHold>& hold, bool can_test);

// Stable allocation: searches retain references to this occupancy and arena.
struct LandSession final {
    LandSessionContent content;
    std::optional<LandDominationHold> domination;
    LandOccupancy occupancy;
    LandZoneCache destination_zones; // derived from occupancy; rebuilt on revision changes
    LandPathArena arena;
    LandSliceScheduler scheduler;
    LandMovement movement;
    [[nodiscard]] std::optional<math::Vec3> builder_attachment(const UnitState& member) const;
    [[nodiscard]] bool order_artillery(const LandMovingSquad& squad, TypeId type,
        const CombatTable& combat, const AbilityTable& abilities) const;
    [[nodiscard]] const LandSessionContent::BuilderSeller* seller(TypeId type) const {
        const auto found = content.builder_sellers.find(type);
        return found == content.builder_sellers.end() ? nullptr : &found->second;
    }
    // WBP-31 uses the first explicit result match for the current buying faction.
    [[nodiscard]] static const LandSessionContent::BuilderOffer* result_offer(
        const LandSessionContent::BuilderSeller& source, FactionId faction, TypeId result) {
        for (const auto& offer : source.offers)
            if (offer.faction == faction && offer.product.constructed == result) return &offer;
        return nullptr;
    }
    [[nodiscard]] std::optional<math::Vec3> build_site(const UnitState& unit) const {
        // A body can be visible before a transport has handed over control.
        for (const auto& flight : landings)
            if (std::binary_search(flight.deployed.begin(), flight.deployed.end(), unit.entity_id)) return std::nullopt;
        if (!garrison_entries.empty()) {
            const auto members = movement.members();
            const auto member = std::lower_bound(members.begin(), members.end(), unit.entity_id,
                [](const auto& row, EntityId id) { return row.object < id; });
            if (member == members.end() || member->object != unit.entity_id
                || garrison_entries.contains(movement.squads()[member->squad].object)) return std::nullopt;
        }
        const auto point = builder_attachment(unit);
        if (!point || !occupancy.terrain().height_at(point->x, point->y)
            || !occupancy.terrain().playable_centre(point->x, point->y).value_or(true)
            || !math::add(point->z, math::Fixed::from_raw(math::Fixed::scale / 10))) return std::nullopt;
        return point;
    }
    std::map<EntityId, LandSearch> searches;
    std::vector<LandSearch*> search_order;
    std::map<EntityId, LandPathRequest> requests;
    // LMF-01..LMF-08: formations whose centre path search has not ended, by lead squad. Retained and hashed.
    std::map<EntityId, LandFormationOrder> formations;
    std::map<EntityId, LandWalkingFormation> walking_formations;
    // Reused proposal buffers, derived each tick and never archived.
    std::vector<LandWalkingFormation*> formation_work;
    std::vector<LandFormationScratch> formation_scratch;
    std::vector<std::optional<math::Fixed>> formation_speeds;
    std::vector<std::int64_t> contact_sides; // per squad: the owner's team, or -1 when neutral or unowned (WLPA-57, #6062)
    std::vector<EntityId> formation_finished;
    // Q1/Q2: retained shared target and next opportunity scan frame for each living squad.
    LandCombatState combat_state;
    std::map<EntityId, LandGarrisonEntry> garrison_entries; // ascending entrant id
    // G-05, WPR-61..63: the rows removed from the live ownership census. Derived, never archived.
    LandProductionIndex residents;
    void change_resident(const UnitState& unit, const bool entering) {
        residents.change({unit.owner, purchase_identity(unit)}, entering, movement.state().tick);
    }
    [[nodiscard]] std::uint64_t resident_count(const LandProductionIndex::Key key, const bool committed,
        const std::uint64_t completed) const {
        return residents.count(key, committed, completed);
    }
    // Pool debits publish with the ledger, before the live roster. If a step stops during
    // economy, exclude only admissions whose debit is still absent from the public ledger.
    LandProductionIndex transfers;
    struct Admission { std::uint64_t pool_version{}, count{}; };
    std::map<LandProductionIndex::Key, Admission> admissions;
    [[nodiscard]] std::uint64_t transfer_count(const PlayerEconomy& account, const TypeId type,
        const bool committed, const std::uint64_t completed) const {
        const LandProductionIndex::Key key{account.player, type};
        auto total = transfers.count(key, committed, completed);
        if (committed && !admissions.empty()) {
            const auto found = admissions.find(key);
            if (found != admissions.end() && found->second.pool_version == account.pool_version)
                total -= found->second.count;
        }
        return total;
    }
    // WLAB-08 (#3238): the tick a Force-disabling carrier's scan last reached each unit that holds a Force-cancelled kind,
    // ascending unit id. Saved state (section 18). An entry older than the window is dropped when the scan runs, so the map
    // holds only units that are Force disabled now or were on the previous tick.
    std::map<EntityId, std::uint64_t> force_disable_stamps;
    // WLAB-16/17 (#3239): the non-default ability motion records, ascending unit id. Saved state (section 19). A record is
    // erased when it returns to the default (undeploy); a dead unit's record stays (nothing reads it).
    std::map<EntityId, LandAbilityMotion> ability_motion;
    // Whether `object` is a squad or member kept off the live roster inside a host.
    [[nodiscard]] const LandGarrisonEntry* garrison_hiding(const EntityId object) const {
        for (const auto& [id, entry] : garrison_entries) {
            static_cast<void>(id);
            if (entry.phase != LandGarrisonPhase::inside && entry.phase != LandGarrisonPhase::waiting_exit) continue;
            for (const auto& unit : entry.hidden) if (unit.state.entity_id == object) return &entry;
        }
        return nullptr;
    }
    std::map<EntityId, LandObjectBinding> bindings; // derived, never archived
    std::vector<LandDirectCount> direct_counts;
    void lose_direct_wrapper(EntityId id, std::uint64_t completed) {
        const auto found = bindings.find(id);
        if (found == bindings.end() || found->second.direct_slot == LandObjectBinding::no_slot) return;
        auto& total = direct_counts[found->second.direct_slot];
        total.stage(completed);
        --total.current;
        found->second.direct_slot = LandObjectBinding::no_slot;
    }
    std::map<EntityId, UnitState> static_roots; // setup poses, rederived on restore, plus the dynamic children
    // LE-OCCUPY: the pad bodies derived from the static roots and the content, refilled each tick; never archived.
    std::vector<LandPadBody> pad_scratch;
    // LC-55: objects the economy created after setup (a pad's construction and its completed child). They are static
    // roots with a binding; the sorted ids are archived so a restore can tell them from a setup identity.
    std::vector<EntityId> dynamic_children;
    // LC-51: companies in flight, ascending sequence; and the ids of every squad and member the landings created, strictly
    // ascending (archived, so a restore can tell them from the setup roster).
    std::vector<LandLanding> landings;
    std::vector<EntityId> landed;
    std::uint64_t next_landing{1};
    // Retained canonical-encoding scratch, never state: per-partition record bytes (worker phase) and the
    // previous tail size. Cleared and refilled every tick; capacity persists so the tick does not allocate.
    using EncodedParts = std::array<std::vector<std::uint8_t>, tick_partition_count>;
    EncodedParts occupation_parts, squad_parts, member_parts, contact_parts, unit_parts;
    // Pure-query scratch, one retained crossing buffer per projectile partition.
    std::array<std::vector<math::Fixed>, tick_partition_count> projectile_crossings;
    math::Fixed target_query_margin{}; // derived once from immutable combat geometry
    // Derived from immutable bindings, including on restore. No per-tick orientation history.
    struct MemberClearance { math::Fixed height, length, width; bool from_water, flying; };
    [[nodiscard]] bool pose_deployment(UnitState& state, const LandMovingMember& member) const;
    [[nodiscard]] bool pose_member(UnitState& state, const LandMovingMember& member, bool grounded) const;
    std::map<TypeId, MemberClearance> member_clearance;
    std::vector<EntityId> ground_transfers; // scratch, sorted before partitioned publication
    std::size_t canonical_size_hint{};
    explicit LandSession(LandSessionContent source, LandOccupancy field)
        : content(std::move(source)), occupancy(std::move(field)) {
        for (const auto& binding : content.companies) {
            const auto& rows = binding.company.locomotion;
            const auto& members = binding.company.members;
            for (std::size_t i = 0; i < binding.members.size() && i < rows.size() && i < members.size(); ++i) {
                const auto height = std::max(rows[i].clearance.value_or(math::Fixed{}), math::Fixed{});
                const auto length = rows[i].overall_length.value_or(math::Fixed{});
                const auto width = rows[i].overall_width.value_or(math::Fixed{});
                if (height.raw() <= 0 && length.raw() <= 0 && width.raw() <= 0) continue;
                const bool flying = core::iequals(members[i].locomotor, "FLYING_LOCOMOTOR");
                if (!flying && !core::iequals(members[i].locomotor, "WALK_LOCOMOTOR")) continue;
                member_clearance.emplace(binding.members[i].type,
                    MemberClearance{height, length, width, !flying && rows[i].clearance_from_water, flying});
            }
        }
    }
};

// LE-OCCUPY (WLPA-66, FD-82, #6976): hands the movement the pads that exist now. A static root whose type has a pad body row
// is one, except a buildable pad (one the economy tracks) that carries no building and no construction: an empty pad is no
// body, so a squad can walk onto it and use it. A root the death commit erased, or a pad whose building is gone, is not one, so
// it leaves discovery and the swept pair guard on the next movement step, and the retained rows that name it resolve at the
// next contact service. False when a pose is out of range.
[[nodiscard]] bool land_refresh_pads(LandSession& land, const std::map<EntityId, PadState>& pad_states);

// WLAB-16 (#7084, land_jump.cpp): whether a member of the movement squad `squad` is jumping (waiting for the lift-off with a
// flight row, flying or coming down). Such a squad takes no order until it has landed.
[[nodiscard]] bool land_squad_jumping(const LandSession& land, std::size_t squad);

} // namespace eawr::sim::tactical::session_detail

namespace eawr::sim::tactical::session_detail {
// WBF-43/48: a local land quit needs a human lobby issuer and an opposing lobby player.
[[nodiscard]] const Player* land_quit_enemy(const TacticalSetup& setup, const VictoryRules& victory,
    const EconomyRules& economy, PlayerId issuer);

// Object commands act on live identities, including members and static roots, without squad order expansion.
[[nodiscard]] inline bool land_object_route(const CommandPayload& payload) {
    return std::holds_alternative<DamagePayload>(payload) || std::holds_alternative<ScriptCaptureDisablePayload>(payload)
        || std::holds_alternative<ScriptGarrisonSpawnPayload>(payload) || std::holds_alternative<ScriptChangeOwnerPayload>(payload);
}

// Orders processed together in the land economy phase, in command order.
[[nodiscard]] inline bool land_economy_route(const CommandPayload& payload) {
    if (const auto* cheat = std::get_if<BattleCheatPayload>(&payload))
        return cheat->kind == BattleCheatKind::grant_credits || cheat->kind == BattleCheatKind::complete
            || cheat->kind == BattleCheatKind::end_battle;
    return std::holds_alternative<BuyPayload>(payload) || std::holds_alternative<CancelPayload>(payload)
        || std::holds_alternative<PadBuildPayload>(payload) || std::holds_alternative<PadSellPayload>(payload)
        || std::holds_alternative<ReinforcePayload>(payload) || std::holds_alternative<CreditGrantPayload>(payload)
        || std::holds_alternative<ScriptCreateObjectPayload>(payload);
}
} // namespace eawr::sim::tactical::session_detail
