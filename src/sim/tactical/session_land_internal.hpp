#pragma once

#include "eawr/sim/tactical/damage.hpp"

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/content.hpp"
#include "eawr/sim/tactical/free_space.hpp"
#include "session_types.hpp"
#include "session_land_sites.hpp"
#include "land_charge_internal.hpp"

#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace eawr::sim::tactical {

// Existing bodies and positions chosen by open-ground searches retain their full clearance.
class LandSpawnFilter final : public LandPlacementFilter {
public:
    struct Body { math::Vec2 position; math::Fixed radius; };
    std::vector<Body> bodies;
    // Keep the full company layout while creating only the members on this descent.
    std::optional<std::size_t> drop_begin;
    const LandPayloadProfile::Ropes* ropes{};
    EntityId join_squad{};
    // LC-43 already checked the hard boxes of peers in the admitted layout. Their
    // soft circles still block any fallback search away from an admitted slot.
    std::vector<math::Vec2> unload_slots;
    std::optional<math::Vec2> squad_centre; // LR5-12: where a transport's soldiers walk to as one squad
    // LR5-14, out: every squad a transport created and the spot it is to stand on.
    struct Walk { EntityId squad{}; math::Vec2 spot; };
    std::vector<Walk> walks;
    std::vector<Body> exact_peers;
    std::optional<math::Vec2> admitted;
    // RCC-031a: a console spawn puts each body on the first free spot of the creation search (PL-03) instead of refusing.
    // Free is the original's test: the box the new object is tried with, unturned, meets no mobile body's world box.
    // `boxes` are the bodies in the way; `peer_boxes` stand on their own slots, which LC-43 already checked.
    bool nearest_free{};
    PlacementBox tried{}; // around the body's own position
    std::vector<PlacementBox> boxes, peer_boxes;
    math::Fixed radius;
    static bool overlaps(const Body& a, const Body& b) {
        math::Vec2 delta;
        math::Fixed distance, sum;
        return !math::try_subtract(a.position.x, b.position.x, delta.x)
            || !math::try_subtract(a.position.y, b.position.y, delta.y)
            || !math::try_length(delta, distance) || !math::try_add(a.radius, b.radius, sum)
            || distance < sum;
    }
    [[nodiscard]] bool box_taken(const math::Vec2 at) const {
        PlacementBox box;
        if (!math::try_add(at.x, tried.min_x, box.min_x) || !math::try_add(at.y, tried.min_y, box.min_y)
            || !math::try_add(at.x, tried.max_x, box.max_x) || !math::try_add(at.y, tried.max_y, box.max_y)) return true;
        const auto meets = [&](const PlacementBox& other) {
            return box.min_x < other.max_x && other.min_x < box.max_x && box.min_y < other.max_y && other.min_y < box.max_y;
        };
        return std::any_of(boxes.begin(), boxes.end(), meets)
            || ((!admitted || at != *admitted) && std::any_of(peer_boxes.begin(), peer_boxes.end(), meets));
    }
    bool rejects(const math::Vec2 position) const override {
        if (nearest_free) return box_taken(position);
        if (!admitted || position != *admitted) {
            for (const auto& body : exact_peers)
                if (overlaps({position, radius}, body)) return true;
        }
        for (const auto& body : bodies)
            if (overlaps({position, radius}, body)) return true;
        return false;
    }
};

} // namespace eawr::sim::tactical

namespace eawr::sim::tactical::session_detail {

// WLAB-35. The same turret arc admits a planted order and the end of an approach.
inline math::Fixed land_barrage_yaw(const CombatProfile& guns) {
    math::Fixed yaw;
    for (const auto& weapon : guns.weapons)
        if (weapon.barrage_shot && weapon.object_turret)
            yaw = std::max(yaw, weapon.object_turret->yaw_extent);
    return yaw;
}

// Remake work policy, independent of machine speed and the retail graph's units.
inline constexpr std::uint64_t land_session_path_budget = 4096;
inline constexpr std::uint64_t land_session_path_slice = 256;

// WLPA-06: the wrapper's company, the live member type and the archived source
// name survive both squad compaction and garrison detachment. Views borrow content.
using LandMemberWidths = std::map<std::tuple<TypeId, TypeId, std::string_view>, std::uint32_t>;
[[nodiscard]] std::optional<LandMemberWidths> land_member_widths(const LandSessionContent& content);

// Section 27. Append alternatives only: the archive writes the variant index as the kind tag.
// Each payload owns its fields and restore invariants. A death after ability service can leave
// an id absent from the live roster until the next service.
struct LandTelekinesis {
    EntityId caster{}, target{};
    std::uint64_t started{}, next_damage{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster != invalid_entity_id && target != invalid_entity_id && caster != target
            && started <= tick && next_damage >= tick && next_damage > started;
    }
    friend bool operator==(const LandTelekinesis&, const LandTelekinesis&) = default;
};
struct LandWhirlwind {
    EntityId caster{};
    std::uint64_t started{};
    std::vector<EntityId> damaged; // ascending, once per cast
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        if (caster == invalid_entity_id || started > tick) return false;
        EntityId previous{};
        for (const auto id : damaged) {
            if (id == invalid_entity_id || id == caster || id <= previous) return false;
            previous = id;
        }
        return true;
    }
    friend bool operator==(const LandWhirlwind&, const LandWhirlwind&) = default;
};
struct LandStunWave {
    LandWhirlwind wave;
    [[nodiscard]] bool valid(std::uint64_t tick) const { return wave.valid(tick); }
};
struct LandStunBlast {
    LandWhirlwind wave;
    [[nodiscard]] bool valid(std::uint64_t tick) const { return wave.valid(tick); }
};
struct LandStunned {
    EntityId unit{};
    std::uint64_t until{};
    [[nodiscard]] bool valid(std::uint64_t tick) const { return unit && until >= tick; }
};
struct LandDrain {
    LandWhirlwind victims; // cast tick and the fixed set gathered on activation
    bool charged{};
    // WLAB-55: a directed drain that ended. The record keeps its caster from starting another one before this tick.
    std::uint64_t ready{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return victims.valid(tick) && (ready == 0 ? !victims.damaged.empty() : charged && victims.damaged.empty());
    }
};
// WLAB-33/34: the passenger is the individual thief, even when a company issued
// the order. The captured vehicle owns its eject timer in the normal ability slot.
struct LandVehicleTheft {
    EntityId thief{}, vehicle{};
    TypeId original{};
    std::uint64_t started{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return thief != invalid_entity_id && vehicle != invalid_entity_id && thief != vehicle && original && started <= tick;
    }
    friend bool operator==(const LandVehicleTheft&, const LandVehicleTheft&) = default;
};
struct LandEarthquake {
    LandTelekinesis channel;
    [[nodiscard]] bool valid(std::uint64_t tick) const { return channel.valid(tick); }
};
struct LandMelee {
    EntityId caster{}, target{};
    std::uint32_t handler{};
    std::uint64_t started{};
    math::Fixed facing{};
    bool attached{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster && target && caster != target && started <= tick;
    }
};
struct LandAreaAttack {
    EntityId caster{}, target{};
    std::uint64_t started{};
    AbilityKind kind{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster && target && caster != target && started <= tick
            && (kind == AbilityKind::flame_thrower || kind == AbilityKind::berserker);
    }
};
struct LandThrow {
    LandWhirlwind flight;
    EntityId target{};
    AbilityKind kind{};
    math::Vec3 position{}, destination{};
    bool returning{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return flight.valid(tick) && target && target != flight.caster
            && (kind == AbilityKind::saber_throw || (kind == AbilityKind::infection && !returning));
    }
};
struct LandInfected {
    EntityId victim{};
    TypeId source{}; // immutable handler identity, not a damage source
    std::uint32_t remaining{}, exposure{}; // zero remaining denotes an exposed recipient
    std::uint64_t observed{};
    [[nodiscard]] bool valid(std::uint64_t tick) const { return victim && source && observed <= tick; }
};
// WLAB-67: lock the command root, but keep the individual animation owner.
struct LandHack {
    EntityId root{}, member{}, target{};
    std::uint64_t finish{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return root && member && target && member != target && root != target && finish >= tick;
    }
    friend bool operator==(const LandHack&, const LandHack&) = default;
};
// A permanent ownership change outlives the source of the conversion.
struct LandConversion {
    EntityId object{};
    TypeId original{};
    PlayerId owner{};
    std::uint64_t started{};
    bool blast{}; // WLAB-83: turned by a conversion blast: no shield recharge, and its hull decays
    [[nodiscard]] bool valid(std::uint64_t tick) const { return object && original && started <= tick; }
    friend bool operator==(const LandConversion&, const LandConversion&) = default;
};
// LR11-20: one delayed confusion per candidate team, with an independent end frame.
struct LandConfusion {
    EntityId caster{}, root{}, leader{};
    std::uint64_t arrival{}, finish{};
    bool applied{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster && root && leader && caster != leader && arrival < finish && finish >= tick
            && (applied ? arrival < tick : arrival >= tick);
    }
    friend bool operator==(const LandConfusion&, const LandConfusion&) = default;
};
// LR11-24: the counters count handler steps, not elapsed seconds.
struct LandCable {
    EntityId caster{}, target{}, root{};
    std::uint64_t started{}, release{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster && target && root && caster != target && started <= tick && (!release || release >= tick);
    }
    friend bool operator==(const LandCable&, const LandCable&) = default;
};
// LR11-38..42: nothing ends it but the unit's death. `every_frame` turns the running service from every
// 30 frames to every frame after its first visit.
struct LandBurning {
    EntityId unit{};
    std::uint64_t next_burn{}, next_run{};
    bool every_frame{};
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return unit && next_burn <= tick + land_burn_interval && next_run <= tick + land_burn_interval;
    }
};
// WGT-104..107 (legacy #3231): one live indigenous spawner. `share` is unset until its type's share was drawn, then off or on;
// the service visits every 30 frames (code value) from a synchronized phase; `units` are the living individuals it created.
inline constexpr std::uint32_t land_indigenous_slot = 0xfffe0020U; // coordinator-reserved
inline constexpr std::uint64_t land_indigenous_interval = 30;
enum class LandSpawnShare : std::uint8_t { unset = 0, off = 1, on = 2 };
struct LandIndigenousSpawner {
    EntityId spawner{};
    LandSpawnShare share{};
    std::uint64_t next_service{}, next_spawn{};
    std::vector<EntityId> units; // strictly ascending
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return spawner && share <= LandSpawnShare::on && next_service <= tick + land_indigenous_interval
            && std::is_sorted(units.begin(), units.end()) && std::adjacent_find(units.begin(), units.end()) == units.end()
            && std::find(units.begin(), units.end(), invalid_entity_id) == units.end();
    }
    friend bool operator==(const LandIndigenousSpawner&, const LandIndigenousSpawner&) = default;
};
// WGT-104: a spawned individual keeps its spawner's position and allowed distance (the WLEN-47 leash) for its lifetime.
struct LandIndigenousHome {
    EntityId unit{};
    math::Vec3 home{};
    math::Fixed leash{};
    [[nodiscard]] bool valid(std::uint64_t) const { return unit != invalid_entity_id; }
    friend bool operator==(const LandIndigenousHome&, const LandIndigenousHome&) = default;
};
// WLEN-46: the wandering service of a live unit with the indigenous behaviour, next visited at `next_visit`.
struct LandWander {
    EntityId unit{};
    std::uint64_t next_visit{};
    [[nodiscard]] bool valid(std::uint64_t tick) const { return unit && next_visit <= tick + land_indigenous_interval; }
    friend bool operator==(const LandWander&, const LandWander&) = default;
};
// WLAB-42: Force lightning holds its caster until its clip ends, or until the bodies of all its victims are gone. The victims
// die in the first frame; the bolts name them still.
struct LandLightning {
    EntityId caster{};
    std::uint64_t started{}, finish{};
    std::vector<EntityId> victims; // the commanded one first
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return caster && started <= tick && finish > started && finish >= tick
            && std::find(victims.begin(), victims.end(), invalid_entity_id) == victims.end();
    }
    friend bool operator==(const LandLightning&, const LandLightning&) = default;
};
using LandOngoingEffect = std::variant<LandTelekinesis, LandWhirlwind, LandStunWave, LandStunned, LandDrain, LandVehicleTheft,
    LandEarthquake, LandMelee, LandHack, LandConversion, LandConfusion, LandCable,
    LandCharge, LandDeployment, LandSpawnClock, LandSummon, LandAreaAttack, LandThrow, LandInfected, LandStunBlast, LandBurning, LandTroopDrop,
    LandLightning, LandIndigenousSpawner, LandIndigenousHome, LandWander>;

// WLAB-83: the units a conversion blast turned, ascending.
[[nodiscard]] inline std::vector<EntityId> land_blast_marks(const std::vector<LandOngoingEffect>& effects) {
    std::vector<EntityId> marked;
    for (const auto& effect : effects)
        if (const auto* change = std::get_if<LandConversion>(&effect); change && change->blast) marked.push_back(change->object);
    std::sort(marked.begin(), marked.end());
    return marked;
}

// Tick-local only. A payload death shares the ordered object journal with blasts,
// but cannot be submitted as a player command or serialized as scripted damage.
struct LandPayloadDeath { EntityId target{}; PlayerId owner{}; };
using LandObjectCommand = std::variant<PlayerCommand, LandPayloadDeath>;

struct LandCombatState {
    std::map<EntityId, LandWeaponClock> weapon_clocks;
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
    bool hovering_host{};         // the host's type hovers. Whether it is off the ground is asked when it dies (G-09)
    std::uint32_t fade_frames{};  // fading: frames left
    // moving (LC-38): the tick the walk to the entrance last found no reachable spot. The squad keeps its earlier walk.
    std::optional<std::uint64_t> unplanned;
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
    std::uint32_t jump_frames{};   // phase 1: the frames waited since the order; phase 2: 1 once the landing place was found clear
    math::Fixed jump_speed{};      // phase 2: the planar speed, units per second
    math::Vec3 jump_position{};    // phases 2 and 3: the flying body's position (the movement body already stands at the landing point)
    [[nodiscard]] bool idle() const noexcept { return locomotor == 0 && deploy == 0 && jump_phase == 0 && projectile == 0; }
    friend bool operator==(const LandAbilityMotion&, const LandAbilityMotion&) = default;
};

// LBS-02/03: a land base shield's committed state. It is rechecked every half second from the tick the shield was first
// seen (LR-SHIELD-PHASE). `down_tick` is the last recheck that found the shield unable to stand.
struct LandBaseShield {
    EntityId object{};
    std::uint64_t first_tick{};
    std::uint8_t state{};          // 0 never set, 1 up, 2 down
    bool upgraded{};               // the owner's base shield cards when the state was last set (LBS-01)
    std::uint64_t down_tick{};
    friend bool operator==(const LandBaseShield&, const LandBaseShield&) = default;
};
inline constexpr std::uint8_t land_shield_up = 1, land_shield_down = 2;

// LBS-07: an AFFECTED_BY_SHIELD unit on the edge of a raised hostile dome, the shield, and where its segment toward the
// shield centre met the dome (the place of its Base_Shield_Penetration_Particle).
struct LandShieldCrossing {
    EntityId unit{}, shield{};
    math::Vec3 contact{};
    friend bool operator==(const LandShieldCrossing&, const LandShieldCrossing&) = default;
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

// Keep the type/owner pair interface for movement and combat. Direct wrappers
// and every console-created body and wrapper retire their correction once.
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
    std::span<const StarbaseEntry> points, PlayerId player, EntityId switching = invalid_entity_id,
    const CombatTable* content = nullptr);
void domination_transfer(std::optional<LandDominationHold>& hold, const VictoryRules& rules,
    std::span<const SnapshotPlayer> players, std::span<const StarbaseEntry> points, StarbaseEntry transfer,
    std::optional<std::int64_t> services, const CombatTable* content = nullptr);
[[nodiscard]] std::optional<PlayerId> service_domination(std::optional<LandDominationHold>& hold, bool can_test);

// WLEN-04: the battle's weather and its random stream. The record it runs in is LandSession::light (WLEN-02).
struct LandEnvironmentState {
    std::uint64_t stream{};
    LandWeatherState weather;
    friend bool operator==(const LandEnvironmentState&, const LandEnvironmentState&) = default;
};

// LR7-05/09/13/15. Outcome 3 means the pair is still approaching.
struct LandDuel {
    std::uint32_t rule{};
    std::array<EntityId, 2> bodies{}, roots{};
    std::array<math::Fixed, 2> health{};
    std::array<math::Vec2, 2> goals{}, starts{};
    std::array<math::Fixed, 2> facings{};
    std::uint32_t travel{}, advanced{}, settled{};
    bool correcting{};
    std::uint32_t outcome{3}, variant{}, elapsed{};
    bool hit{};
};

// WLAB-84: a deploying, deployed or undeploying independent member as it stood before an owner change. No member: none.
struct LandDeploymentHold {
    std::size_t squad{};
    EntityId member{};
    TypeId type{};
    AbilitySlot slot{};
    std::uint64_t issued{};
};

// Stable allocation: searches retain references to this occupancy and arena.
// LC-64..68: a player's orbital bombardment. `available` is the previous service's verdict, which a call reads;
// `available_frame` is the first frame the recharge allows one.
struct LandBombardment {
    PlayerId player{};
    bool available{}, active{};
    std::uint64_t available_frame{}, next_shot_frame{};
    std::uint32_t shot{}, salvo{}, distribution_index{};
    math::Vec3 target{};
    friend bool operator==(const LandBombardment&, const LandBombardment&) = default;
};

// LC-60/61: one bomber of a bombing run and its marker: where it flies, its pitch (degrees, climbing positive) on the run's
// fixed heading, the end of its path, its marker point, its state and its weapon's next frame. land_bombing_build and
// land_bombing_remove are the only places a bomber enters or leaves a run.
inline constexpr std::size_t land_bombers_per_run = 3; // LC-60: the debug build's code count
enum class LandBomberState : std::uint8_t { approaching = 0, attacking = 1, leaving = 2 };
struct LandBomber {
    math::Vec3 position{}, end{}, marker{};
    math::Fixed pitch{};
    LandBomberState state{LandBomberState::approaching};
    std::uint64_t next_fire{};
    std::uint32_t pulse{}; // shots of the current burst already fired
    EntityId object{invalid_entity_id}; // LC-61: the live bomber the record poses, from the service of the run's first frame
    friend bool operator==(const LandBomber&, const LandBomber&) = default;
};
// LC-58..61: a player's bombing runs. `available` is the previous service's verdict, which a call reads; `available_frame` is
// the first frame the recharge allows one; `last_run_frame` is the start of the latest run (none before the first).
struct LandBombingRun {
    PlayerId player{};
    bool available{}, active{};
    std::uint64_t available_frame{};
    std::optional<std::uint64_t> last_run_frame;
    math::Fixed heading{}; // the run's heading in turns, shared by its bombers
    std::vector<LandBomber> bombers;
    friend bool operator==(const LandBombingRun&, const LandBombingRun&) = default;
};

struct LandSession final {
    LandSessionContent content;
    bool automatic_deployment{};
    std::vector<LandDuel> duels;
    [[nodiscard]] const LandDuel* duel(EntityId id) const {
        for (const auto& pair : duels)
            if (pair.bodies[0] == id || pair.bodies[1] == id || pair.roots[0] == id || pair.roots[1] == id) return &pair;
        return nullptr;
    }
    std::optional<LandDominationHold> domination;
    std::uint32_t light{}; // R-SEL-03: the index drawn at setup, saved so a loaded battle keeps it
    LandEnvironmentState environment; // saved only when the content has environment records
    LandOccupancy occupancy;
    LandZoneCache destination_zones; // derived from occupancy; rebuilt on revision changes
    LandPathArena arena;
    LandSliceScheduler scheduler;
    LandMovement movement;
    // The weather scenario of the current environment; null: no weather.
    [[nodiscard]] const LandWeatherScenario* weather_scenario() const {
        return content.environments.empty() ? nullptr
            : land_weather_scenario(content.weather, content.environments[light]);
    }
    [[nodiscard]] std::optional<math::Vec3> builder_attachment(const UnitState& member) const;
    [[nodiscard]] bool shield_stowed(const UnitState& unit) const;
    [[nodiscard]] bool order_artillery(const LandMovingSquad& squad, TypeId type, const CombatTable& combat) const;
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
    // LR5-14/16: a squad or body of a company that is still unloading. It cannot be selected and takes no order until
    // the finalize step hands over the whole company.
    [[nodiscard]] bool unloading(const EntityId id) const noexcept {
        return std::any_of(landings.begin(), landings.end(), [id](const auto& flight) {
            return std::binary_search(flight.deployed.begin(), flight.deployed.end(), id);
        });
    }
    [[nodiscard]] std::optional<math::Vec3> build_site(const UnitState& unit) const {
        // A body can be visible before a transport has handed over control.
        if (unloading(unit.entity_id)) return std::nullopt;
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
    std::vector<math::Fixed> contact_team_gaps; // per squad: 20 times a team container's formation spacing (WLPA-25)
    std::vector<math::Fixed> contact_team_intervals;
    std::vector<LandPushPrediction> push_predictions;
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
    std::vector<LandBaseShield> base_shields; // ascending object; saved state (section 18)
    std::vector<LandShieldCrossing> shield_crossings; // ascending unit; saved state (section 18)
    [[nodiscard]] bool crossing_shield(const EntityId unit) const noexcept {
        const auto found = std::lower_bound(shield_crossings.begin(), shield_crossings.end(), unit,
            [](const LandShieldCrossing& row, const EntityId key) { return row.unit < key; });
        return found != shield_crossings.end() && found->unit == unit;
    }
    std::vector<LandOngoingEffect> ongoing_effects; // activation order
    // Derived like a research cap, including on restore. The base locomotor never changes.
    [[nodiscard]] std::optional<math::Fixed> rush_speed(EntityId id, TypeId type,
        std::span<const LandOngoingEffect> effects) const {
        if (effects.empty()) return {};
        const auto* spin = content.attack(type, AbilityKind::berserker);
        if (spin) for (const auto& effect : effects) {
            const auto* area = std::get_if<LandAreaAttack>(&effect);
            if (area && area->caster == id && area->kind == AbilityKind::berserker) return spin->speed;
        }
        return {};
    }
    [[nodiscard]] const LandBurnRule* burning(EntityId id, TypeId type, std::span<const LandOngoingEffect> effects) const {
        if (content.burning.empty() || effects.empty()) return nullptr;
        const auto rule = content.burning.find(type);
        if (rule == content.burning.end()) return nullptr;
        for (const auto& effect : effects)
            if (const auto* fire = std::get_if<LandBurning>(&effect); fire && fire->unit == id) return &rule->second;
        return nullptr;
    }
    // LR11-41: ignition takes a member out of its team, and team infantry has nothing else to move it.
    // The burning members that stand still, ascending. Derived from saved effects every time, never saved.
    [[nodiscard]] std::vector<EntityId> standing_burners() const {
        std::vector<EntityId> result;
        if (content.burning.empty()) return result;
        for (const auto& effect : ongoing_effects) {
            const auto* fire = std::get_if<LandBurning>(&effect);
            const auto binding = fire ? bindings.find(fire->unit) : bindings.end();
            if (binding == bindings.end()) continue;
            const auto rule = content.burning.find(binding->second.first);
            if (rule != content.burning.end() && !rule->second.walks) result.push_back(fire->unit);
        }
        std::sort(result.begin(), result.end());
        return result;
    }
    // LR11-41: which burning units are alone in their squad. Their run speed also sets the squad's, so a change of
    // either column means the speeds must be read again.
    [[nodiscard]] std::vector<std::pair<EntityId, bool>> burning_alone() const {
        std::vector<std::pair<EntityId, bool>> result;
        if (content.burning.empty()) return result;
        const auto members = movement.members();
        for (const auto& effect : ongoing_effects) {
            const auto* fire = std::get_if<LandBurning>(&effect);
            if (!fire) continue;
            const auto body = std::lower_bound(members.begin(), members.end(), fire->unit,
                [](const auto& row, EntityId id) { return row.object < id; });
            result.emplace_back(fire->unit, body != members.end() && body->object == fire->unit && movement.member_count(body->squad) == 1);
        }
        return result;
    }
    [[nodiscard]] const LandTroopDrop* troop_drop(EntityId carrier) const {
        for (const auto& effect : ongoing_effects)
            if (const auto* drop = std::get_if<LandTroopDrop>(&effect); drop && drop->carrier == carrier) return drop;
        return nullptr;
    }
    [[nodiscard]] bool can_deploy(EntityId carrier, std::uint32_t limit) const {
        if (troop_drop(carrier)) return false;
        for (const auto& effect : ongoing_effects) {
            const auto* team = std::get_if<LandDeployment>(&effect);
            if (team && team->carrier == carrier && limit) --limit;
        }
        return limit != 0;
    }
    [[nodiscard]] bool held_by_throw(const LandThrow& shot) const {
        if (shot.kind != AbilityKind::infection) return true;
        const auto binding = bindings.find(shot.flight.caster);
        const auto* toss = binding == bindings.end() ? nullptr : content.attack(binding->second.first, shot.kind);
        return toss && movement.state().tick - shot.flight.started < toss->toss_release_frame;
    }
    // WLAB-66: a move order given during the toss is dropped, not kept for later. The release comes after its
    // tick's orders, so the first accepted order is one tick later. UNVERIFIED for a squad of several members.
    [[nodiscard]] bool throw_refuses_move(EntityId id, std::uint64_t tick) const {
        for (const auto& effect : ongoing_effects) {
            const auto* shot = std::get_if<LandThrow>(&effect);
            if (!shot || shot->flight.caster != id || shot->kind != AbilityKind::infection) continue;
            const auto binding = bindings.find(id);
            const auto* toss = binding == bindings.end() ? nullptr : content.attack(binding->second.first, shot->kind);
            if (toss && toss->toss_release_frame && tick - shot->flight.started <= toss->toss_release_frame) return true;
        }
        return false;
    }
    [[nodiscard]] bool held_by_attack(EntityId id) const {
        for (const auto& effect : ongoing_effects) {
            if (const auto* shot = std::get_if<LandThrow>(&effect); shot && shot->flight.caster == id && held_by_throw(*shot))
                return true;
            // WLAB-66: the thrower stands until its bomb is in the air.
            if (const auto* bomb = std::get_if<LandCharge>(&effect); bomb && bomb->caster == id && bomb->winding()) return true;
            if (const auto* area = std::get_if<LandAreaAttack>(&effect);
                area && area->caster == id && area->kind == AbilityKind::flame_thrower) return true;
            if (const auto* strike = std::get_if<LandMelee>(&effect);
                strike && (strike->caster == id || (strike->attached && strike->target == id))) return true;
            if (const auto* quake = std::get_if<LandEarthquake>(&effect); quake && quake->channel.caster == id) return true;
            if (const auto* stun = std::get_if<LandStunned>(&effect); stun && stun->unit == id) return true;
            if (const auto* bolt = std::get_if<LandLightning>(&effect); bolt && bolt->caster == id) return true;
            if (const auto* hack = std::get_if<LandHack>(&effect); hack && hack->member == id) return true;
            if (const auto* drain = std::get_if<LandDrain>(&effect); drain && !drain->charged && drain->victims.caster == id) return true;
            if (const auto* hold = std::get_if<LandTelekinesis>(&effect);
                hold && (hold->target == id || hold->caster == id)) return true;
        }
        return false;
    }
    struct AttackHit {
        EntityId target{};
        PlayerId owner{};
        math::Fixed amount{};
        std::optional<Hit> projectile{};
        bool flame{}; // LR11-38: sets a combustible victim on fire instead of hurting it
        DamageKind kind{DamageKind::unspecified}; // UA-07
    };
    std::vector<std::pair<EntityId, EntityId>> lightning; // command to same-tick impact
    std::set<EntityId> stun_reveals; // presentation only, this frame
    std::set<EntityId> quick_reveals; // presentation only, this tick: other cloak ends with the 0.3 s fade (WST-05)
    std::vector<EntityId> throw_holds; // transient, ascending: throwers whose movement was held this tick
    // LC-31: a standing body whose gun has no turret, with the target it turns to this tick (none: it has none in reach).
    struct BodyAim {
        EntityId body{}, target{};
        math::Fixed heading{};
        bool ready{}; // this tick's turn ends on the target
    };
    std::vector<BodyAim> body_aims; // transient, ascending body
    std::vector<AttackHit> attack_hits; // transient, drained by the same tick's impact journal
    // WLAB-85: presentation only. The tick's cues until its snapshot takes them, in service order.
    std::vector<LandAbilityCue> cues;
    void cue(const LandAbilityCue::Moment moment, const AbilityKind kind, const std::uint64_t tick, const LiveUnit& caster,
        const LiveUnit& object, const EntityId target = invalid_entity_id) {
        const auto& at = object.state;
        cues.push_back({tick, moment, kind, caster.state.type_id, caster.state.entity_id, at.entity_id, target,
            at.type_id, at.owner, at.position, 0});
    }
    // The objects a hold keeps, each with its first caster: one row however many heroes shake the same structure.
    struct Lift {
        EntityId object{};
        AbilityKind kind{};
        EntityId caster{};
        TypeId holder{};
        [[nodiscard]] std::pair<EntityId, AbilityKind> key() const { return {object, kind}; }
    };
    [[nodiscard]] std::vector<Lift> lifts() const {
        std::vector<Lift> result;
        for (const auto& effect : ongoing_effects) {
            const auto* quake = std::get_if<LandEarthquake>(&effect);
            const auto* hold = quake ? &quake->channel : std::get_if<LandTelekinesis>(&effect);
            if (!hold) continue;
            const auto caster = bindings.find(hold->caster);
            result.push_back({hold->target, quake ? AbilityKind::none : AbilityKind::force_telekinesis, hold->caster,
                caster == bindings.end() ? TypeId{} : caster->second.first});
        }
        std::ranges::stable_sort(result, {}, &Lift::key);
        const auto repeated = std::ranges::unique(result, {}, &Lift::key);
        result.erase(repeated.begin(), repeated.end());
        return result;
    }
    // WLAB-16/17 (#3239): the non-default ability motion records, ascending unit id. Saved state (section 19). A record is
    // erased when it returns to the default (undeploy); a dead unit's record stays (nothing reads it).
    std::map<EntityId, LandAbilityMotion> ability_motion;
    [[nodiscard]] bool alternate_projectile(EntityId id) const noexcept {
        const auto mode = ability_motion.find(id);
        return mode != ability_motion.end() && mode->second.projectile == 1;
    }
    // LC-64..68: one record per player with a bombardment row, ascending player. Saved state.
    std::vector<LandBombardment> bombardments;
    // LC-58..61: one record per player with a bombing run row, ascending player. Saved state.
    std::vector<LandBombingRun> bombing_runs;
    // Whether `object` is a squad or member kept off the live roster inside a host.
    void cancel_boarding(EntityId id) {
        const auto entry = garrison_entries.find(id);
        if (entry != garrison_entries.end() && (entry->second.phase == LandGarrisonPhase::moving
            || entry->second.phase == LandGarrisonPhase::fading)) garrison_entries.erase(entry);
    }
    [[nodiscard]] const LandGarrisonEntry* garrison_hiding(const EntityId object) const {
        for (const auto& [id, entry] : garrison_entries) {
            static_cast<void>(id);
            if (entry.phase != LandGarrisonPhase::inside && entry.phase != LandGarrisonPhase::waiting_exit) continue;
            for (const auto& unit : entry.hidden) if (unit.state.entity_id == object) return &entry;
        }
        return nullptr;
    }
    // LC-100, LR8-22: a hovering transport takes its occupants down with it only while it is off the ground: rising, up or
    // coming down. On the ground, or without a locomotor, it releases them like any other host. Ask while the host is still
    // in movement.
    [[nodiscard]] bool garrison_dies_with_host(const LandGarrisonEntry& entry) const {
        if (!entry.hovering_host) return false;
        const auto squads = movement.squads();
        const auto members = movement.members();
        return std::any_of(members.begin(), members.end(), [&](const LandMovingMember& member) {
            return member.hover > math::Fixed{} && (member.object == entry.host
                || (member.squad < squads.size() && squads[member.squad].object == entry.host));
        });
    }
    std::map<EntityId, LandObjectBinding> bindings; // derived, never archived
    std::vector<LandDirectCount> direct_counts;
    void retire_production_exclusion(EntityId id, std::uint64_t completed) {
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
    struct FlightRoof { LandBox footprint; math::Fixed top; };
    std::vector<FlightRoof> flight_roofs; // LR6-16: rebuilt with the pad poses, never archived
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
    EncodedParts occupation_parts, squad_parts, member_parts, walker_parts, contact_parts, unit_parts;
    // Pure-query scratch, one retained crossing buffer per projectile partition.
    std::array<std::vector<math::Fixed>, tick_partition_count> projectile_crossings;
    math::Fixed target_query_margin{}; // derived once from immutable combat geometry
    // Derived from immutable bindings, including on restore. No per-tick orientation history.
    struct MemberClearance { math::Fixed height, length, width; bool from_water, flying; math::Fixed loiter, strafe, prepare, lift; };
    [[nodiscard]] bool pose_deployment(UnitState& state, const LandMovingMember& member) const;
    [[nodiscard]] bool pose_member(UnitState& state, const LandMovingMember& member, bool grounded,
        const math::Vec3* flight_origin = nullptr, const math::Quat* orientation = nullptr,
        const math::Vec3* destination = nullptr) const;
    std::map<TypeId, MemberClearance> member_clearance;
    std::vector<EntityId> ground_transfers; // scratch, sorted before partitioned publication
    // WLAB-34/67/69: this tick's bribes, conversions, hacks and thefts in commit order, for the victory test of the old owner.
    // Scratch: written before the victory census and emptied by it, so it is never archived.
    struct OwnerChange { UnitState before, after; };
    std::vector<OwnerChange> owner_changes;
    bool loiters{};                         // #10877: a company has a flyer with a loiter speed
    bool hovers{};                          // LR13-26: a company has a walker with a hover height
    std::vector<std::uint8_t> hover_holds;  // scratch, one per movement member: it rose or came down this tick
    std::vector<math::Fixed> loiter_steps;  // scratch, one per movement member
    std::vector<std::optional<LandAttackRun>> attack_runs; // scratch, LR6-18, parallel to loiter_steps
    std::size_t canonical_size_hint{};
    explicit LandSession(LandSessionContent source, LandOccupancy field)
        : content(std::move(source)), occupancy(std::move(field)) {
        automatic_deployment = std::any_of(content.fire_deployments.begin(), content.fire_deployments.end(),
            [](const auto& entry) { return entry.second.automatic && entry.second.clocks; });
        for (const auto& binding : content.companies) {
            const auto& rows = binding.company.locomotion;
            const auto& members = binding.company.members;
            for (std::size_t i = 0; i < binding.members.size() && i < rows.size() && i < members.size(); ++i) {
                const auto height = std::max(rows[i].clearance.value_or(math::Fixed{}), math::Fixed{});
                const auto length = rows[i].overall_length.value_or(math::Fixed{});
                const auto width = rows[i].overall_width.value_or(math::Fixed{});
                const bool flying = core::iequals(members[i].locomotor, "FLYING_LOCOMOTOR");
                if (!flying && height.raw() <= 0 && length.raw() <= 0 && width.raw() <= 0) continue;
                if (!flying && !core::iequals(members[i].locomotor, "WALK_LOCOMOTOR")) continue;
                member_clearance.emplace(binding.members[i].type,
                    MemberClearance{height, length, width, !flying && rows[i].clearance_from_water, flying,
                        flying ? rows[i].loiter_speed.value_or(math::Fixed{}) : math::Fixed{},
                        rows[i].strafe_distance.value_or(math::Fixed{}), rows[i].prepare_strafe_height.value_or(math::Fixed{}),
                        rows[i].flight_lift.value_or(math::Fixed::from_ratio(4, 5).value())});
                loiters = loiters || flying;
                hovers = hovers || (!flying && height > math::Fixed{});
            }
        }
    }
};

// RCC-031a: adds the world box of every mobile body on the field to a console spawn's filter. False on overflow.
[[nodiscard]] bool land_block_movers(const LandSession& land, LandSpawnFilter& filter);

// LE-OCCUPY (WLPA-66, FD-82, #6976): hands the movement the pads that exist now. A static root whose type has a pad body row
// is one, except a buildable pad (one the economy tracks) that carries no building and no construction: an empty pad is no
// body, so a squad can walk onto it and use it. A root the death commit erased, or a pad whose building is gone, is not one, so
// it leaves discovery and the swept pair guard on the next movement step, and the retained rows that name it resolve at the
// next contact service. False when a pose is out of range.
[[nodiscard]] bool land_refresh_pads(LandSession& land, const std::map<EntityId, PadState>& pad_states,
    std::span<const LiveUnit> live);

// WLAB-16 (#7084, land_jump.cpp): whether a member of the movement squad `squad` is jumping (waiting for the lift-off with a
// flight row, flying or coming down). Such a squad takes no order until it has landed.
[[nodiscard]] bool land_squad_jumping(const LandSession& land, std::size_t squad);
// WLAB-16: the squads whose members are all in level flight, in roster order.
[[nodiscard]] std::vector<EntityId> land_airborne_squads(const LandSession& land);

} // namespace eawr::sim::tactical::session_detail

namespace eawr::sim::tactical::session_detail {
// WBF-43/48: a local land quit needs a human lobby issuer and an opposing lobby player.
[[nodiscard]] const Player* land_quit_enemy(const TacticalSetup& setup, const VictoryRules& victory,
    const EconomyRules& economy, PlayerId issuer);

// Object commands act on live identities, including members and static roots, without squad order expansion.
[[nodiscard]] inline bool land_object_route(const CommandPayload& payload) {
    return std::holds_alternative<DamagePayload>(payload) || std::holds_alternative<ScriptCaptureDisablePayload>(payload)
        || std::holds_alternative<ScriptGarrisonSpawnPayload>(payload) || std::holds_alternative<ScriptChangeOwnerPayload>(payload)
        || std::holds_alternative<ScriptInvulnerablePayload>(payload) || std::holds_alternative<ScriptEnableBehaviorPayload>(payload)
        || battle_heal(payload);
}

// Orders processed together in the land economy phase, in command order.
[[nodiscard]] inline bool land_economy_route(const CommandPayload& payload) {
    if (const auto* cheat = std::get_if<BattleCheatPayload>(&payload))
        return cheat->kind == BattleCheatKind::grant_credits || cheat->kind == BattleCheatKind::complete
            || cheat->kind == BattleCheatKind::end_battle;
    return std::holds_alternative<BuyPayload>(payload) || std::holds_alternative<CancelPayload>(payload)
        || std::holds_alternative<PadBuildPayload>(payload) || std::holds_alternative<PadSellPayload>(payload)
        || std::holds_alternative<ReinforcePayload>(payload) || std::holds_alternative<CreditGrantPayload>(payload)
        || std::holds_alternative<AiReservationDebitPayload>(payload)
        || std::holds_alternative<ScriptCreateObjectPayload>(payload);
}
} // namespace eawr::sim::tactical::session_detail
