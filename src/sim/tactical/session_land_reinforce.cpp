#include "session_impl.hpp"
#include "session_land_garrison.hpp"
#include "session_land_direct.hpp"
#include "session_land_hunt.hpp"
#include "session_land_sites.hpp"
#include "pads_internal.hpp"
#include "session_tick.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>

namespace eawr::sim::tactical {
namespace {
using math::Fixed;

// LR5-07: do two landing transports' oriented boxes (half extents from the transports' own collision data) intersect in the plane?
// Separating-axis test on the four box axes. A transport with no box (no model) never overlaps.
Fixed fmul(const Fixed a, const Fixed b) noexcept {
    Fixed result;
    return math::try_multiply(a, b, result) ? result : Fixed::from_raw(std::numeric_limits<std::int64_t>::max() / 4);
}
Fixed fadd(const Fixed a, const Fixed b) noexcept {
    Fixed result;
    return math::try_add(a, b, result) ? result : Fixed::from_raw(std::numeric_limits<std::int64_t>::max() / 4);
}
Fixed absolute(const Fixed a) noexcept { return a.raw() < 0 ? Fixed::from_raw(-a.raw()) : a; }

bool landing_boxes_overlap(const session_detail::LandLanding& a, const units::LandLandingData& box_a,
    const session_detail::LandLanding& b, const units::LandLandingData& box_b) noexcept {
    if (box_a.half_x.raw() <= 0 || box_a.half_y.raw() <= 0 || box_b.half_x.raw() <= 0 || box_b.half_y.raw() <= 0) return false;
    const auto turn = [](const Fixed yaw) -> std::optional<math::SinCos> {
        const auto facing = math::divide(yaw, Fixed::from_raw(360 * Fixed::scale));
        if (!facing) return std::nullopt;
        return math::sin_cos_turn(facing.value());
    };
    const auto angle_a = turn(a.yaw), angle_b = turn(b.yaw);
    if (!angle_a || !angle_b) return false;
    struct Axis { Fixed x, y; };
    const Axis ua{angle_a->cosine, angle_a->sine}, va{Fixed::from_raw(-angle_a->sine.raw()), angle_a->cosine};
    const Axis ub{angle_b->cosine, angle_b->sine}, vb{Fixed::from_raw(-angle_b->sine.raw()), angle_b->cosine};
    const auto dot = [](const Axis& p, const Axis& q) { return fadd(fmul(p.x, q.x), fmul(p.y, q.y)); };
    Axis delta;
    if (!math::try_subtract(b.position.x, a.position.x, delta.x) || !math::try_subtract(b.position.y, a.position.y, delta.y)) return false;
    for (const auto& axis : {ua, va, ub, vb}) {
        const auto radius_a = fadd(fmul(box_a.half_x, absolute(dot(ua, axis))), fmul(box_a.half_y, absolute(dot(va, axis))));
        const auto radius_b = fadd(fmul(box_b.half_x, absolute(dot(ub, axis))), fmul(box_b.half_y, absolute(dot(vb, axis))));
        if (absolute(dot(delta, axis)) > fadd(radius_a, radius_b)) return false;
    }
    return true;
}

// Restrict every per-member vector to one unload call. LC-01..03 still group the successful placements.
LandCompanyBinding group_binding(const LandCompanyBinding& whole, const session_detail::LandUnloadRange group) {
    LandCompanyBinding part = whole;
    part.company.members.clear(); part.company.locomotion.clear(); part.company.member_garrisons.clear(); part.members.clear();
    for (auto index = group.begin; index < group.end; ++index) {
        part.company.members.push_back(whole.company.members[index]);
        if (index < whole.company.locomotion.size()) part.company.locomotion.push_back(whole.company.locomotion[index]);
        if (index < whole.company.member_garrisons.size()) part.company.member_garrisons.push_back(whole.company.member_garrisons[index]);
        if (index < whole.members.size()) part.members.push_back(whole.members[index]);
    }
    return part;
}

// LR5-12: a squad whose spot lies this near ends its order at once and stays at the transport.
constexpr auto land_squad_walk_minimum = Fixed::from_raw(40 * Fixed::scale);

void face_as_transport(session_detail::LandSession& land, const std::vector<session_detail::LiveUnit>& live,
    const session_detail::LandLanding& landing) {
    const auto turns = math::divide(landing.yaw, Fixed::from_raw(360 * Fixed::scale));
    if (!turns) return;
    const auto heading = math::sin_cos_turn(turns.value());
    for (std::size_t index = 0; index < land.movement.squads().size(); ++index) {
        const auto& squad = land.movement.squads()[index];
        // The turn makes the order idle, so it is given once. A redirected or waiting unit keeps its own facing.
        if (squad.order != LandMoveOrder::reached || squad.has_formation || squad.generic_team || !land.movement.single_body(index)
            || !std::binary_search(landing.deployed.begin(), landing.deployed.end(), squad.object)
            || land.searches.contains(squad.object) || land.garrison_entries.contains(squad.object)) continue;
        const auto members = land.movement.members();
        const auto member = std::find_if(members.begin(), members.end(), [index](const auto& row) { return row.squad == index; });
        if (member == members.end() || member->state != LandWalkState::stopped || member->speed != Fixed{}
            || squad.speed != Fixed{}) continue;
        const auto* body = session_detail::land_live_unit(live, member->object);
        if (!body || (body->combat && body->combat->attack_target != invalid_entity_id)) continue;
        math::Vec2 ahead;
        if (math::try_add(member->position.x, heading.cosine, ahead.x) && math::try_add(member->position.y, heading.sine, ahead.y))
            static_cast<void>(land.movement.turn_in_place(index, ahead, {}));
    }
}

const LandCompanyBinding* company_binding(const LandSessionContent& content, const TypeId type) noexcept {
    const auto found = std::find_if(content.companies.begin(), content.companies.end(),
        [type](const LandCompanyBinding& row) { return row.type == type; });
    return found != content.companies.end() ? &*found : nullptr;
}
}

std::optional<std::span<const EntityId>> TacticalSession::land_pending_deployment(const std::size_t index) const noexcept {
    if (!impl_->land || index >= impl_->land->landings.size()) return std::nullopt;
    return std::span<const EntityId>{impl_->land->landings[index].deployed};
}

bool TacticalSession::land_purchase_pending(const PlayerId owner, const std::uint64_t token) const noexcept {
    if (!impl_->land) return false;
    const auto& pending = impl_->land->landings;
    return std::any_of(pending.begin(), pending.end(), [&](const auto& landing) {
        return landing.owner == owner && landing.pool_token == token
            && landing.phase_of() != session_detail::LandLandingPhase::departing;
    });
}

const LandCompanyBinding* TacticalSession::land_company_binding(const TypeId type) const noexcept {
    return impl_->land ? company_binding(impl_->land->content, type) : nullptr;
}

// LC-48 (#5894): the Update_Tactical_Population_Cap query. The faction base capacity plus the capacity of every live object
// the player owns; multiplayer adds the live objects of its allies. The retail refresh cadence is not located, so the value
// is taken at the moment a reinforcement is asked for.
std::int64_t TacticalSession::Impl::land_capacity(const PlayerId owner, const UnitStage* staged) const {
    const auto& rules = land->content.reinforcement;
    std::int64_t total = rules.base_capacity;
    if (rules.capacities.empty()) return total;
    const auto add = [&](const auto& state, const auto& health) {
        if (health && health->hull.raw() <= 0) return;
        const auto capacity = rules.capacity(state.type_id);
        if (capacity && (state.owner == owner || (rules.multiplayer && allied(state.owner, owner)))) total += capacity;
    };
    if (staged) {
        for (const auto& [id, unit] : *staged) {
            static_cast<void>(id);
            add(unit.state, unit.durability);
        }
    } else {
        for (const auto& unit : current_snapshot->instances()) add(unit, unit.durability);
    }
    return total;
}

// LC-46/47: Get_Max_Company_Count. An unknown player has no cap (0).
std::int64_t TacticalSession::Impl::land_company_cap(const PlayerId owner, const std::int64_t capacity) const {
    const auto& rules = land->content.reinforcement;
    if (rules.multiplayer) {
        const auto curve = rules.cap(owner);
        return curve ? std::min(capacity, *curve) : 0;
    }
    if (player_of(owner) == nullptr) return 0;
    std::int64_t maximum = rules.max_ground_forces;
    if (owner != rules.defender) maximum = std::min(capacity, maximum);
    return maximum;
}

// LC-48/50: Get_Current_Company_Count. Population shares of the owner's objects plus a whole company value for each of its
// companies still in flight; floor, plus one when the fraction exceeds Allow_Reinforcement_Percentage_Normalized.
std::int64_t TacticalSession::Impl::land_company_count(const PlayerId owner, const std::map<EntityId, PopulationShare>& owner_shares,
    const UnitStage* staged) const {
    const auto& rules = land->content.reinforcement;
    std::int64_t total = 0;
    for (const auto& [id, share] : owner_shares) {
        // A member killed earlier in this frame no longer counts, whether or not the economy service purged its share yet.
        // A member inside a garrison host (G-05) keeps counting against the cap.
        if (share.owner != owner) continue;
        const bool present = staged ? staged->find(id) != staged->end() : handles.contains(id);
        if (present || land->garrison_hiding(id) != nullptr) total += share.share;
    }
    for (const auto& landing : land->landings) {
        // LR5-16: finalization removes the transport's population registration; a departing transport no longer charges.
        if (landing.owner != owner || landing.phase_of() == session_detail::LandLandingPhase::departing) continue;
        const auto* binding = company_binding(land->content, landing.company);
        if (binding != nullptr) total += population_share(binding->company.population_value.value_or(0), 1);
    }
    return population_count(total, rules.allow_fraction);
}

std::int64_t TacticalSession::Impl::land_company_room(const PlayerId owner,
    const std::map<EntityId, PopulationShare>& owner_shares, const UnitStage* staged) const {
    return land_company_cap(owner, land_capacity(owner, staged)) - land_company_count(owner, owner_shares, staged);
}

std::optional<std::int64_t> TacticalSession::land_reinforcement_room(const PlayerId player) const {
    if (!impl_->land || !impl_->land->content.reinforcement.enabled || impl_->setup.campaign) return std::nullopt;
    // WR-80, WAS-07: no weakened-company bonus. Only the planner clamps a deficit.
    return std::max<std::int64_t>(0, impl_->land_company_room(player, impl_->shares, nullptr));
}

// #7190: the verdict of a drop at `point`, asked by the player's preview and drop check. The same two refusals the Reinforce
// command applies after the pool check (cap room, then the whole-company admission), against the completed world; the pool
// entry itself is the caller's to check. Nothing is written.
core::Result<bool> TacticalSession::Impl::land_reinforcement_point(const PlayerId player, const TypeId type,
    const math::Vec3& point) const {
    using Valid = core::Result<bool>;
    const auto& rules = land->content.reinforcement;
    const auto* binding = company_binding(land->content, type);
    const auto* account = economy.player(player);
    if (!rules.enabled || binding == nullptr || account == nullptr) return Valid::success(false);
    UnitStage staged(sorted_live());
    const std::int64_t population = binding->company.population_value.value_or(0);
    if (population > land_company_room(player, shares, &staged))
        return Valid::success(false);
    return land_company_admission(*binding, player, math::Vec3{point.x, point.y, Fixed{}}, account->reinforcement_yaw, staged);
}

// RCC-031: use the same physical contract for completion and execution. Purchase
// prerequisites, prices and limits belong to Buy, even for a unique hero.
bool land_console_company(const LandSessionContent& land, const LandCompanyBinding& binding, const EconomyRules& economy) {
    const auto& company = binding.company;
    if (!land.reinforcement.enabled || !binding.type
        // #10887: a direct object is one body, under its own type or a placement alias.
        || (company.direct_object && binding.members.size() != 1)
        || binding.members.empty() || binding.members.size() != company.members.size()
        || binding.members.size() >= script_reference_member_limit) return false;
    const auto restricted = [&](TypeId type) {
        if (economy.disabled_types.contains(type) || economy.upgrade(type) || economy.pads.point(type)
            || economy.pads.child(type) || land.reinforcement.point(type) || land.reinforcement.capacity(type)
            || land.reinforcement.prevention(type)) return true;
        // child() keys the unfinished offer. A completed id must not also
        // select a company, a physical member or its contained passenger.
        if (std::any_of(economy.pads.construction.begin(), economy.pads.construction.end(),
                [type](const auto& row) { return row.constructed == type; })) return true;
        for (const auto& menu : economy.menus) {
            const auto* option = menu.find(type);
            if (option && (!option->available || option->kind != BuildKind::unit)) return true;
        }
        return false;
    };
    if (restricted(binding.type)) return false;
    for (std::size_t i = 0; i < binding.members.size(); ++i) {
        const auto& member = company.members[i];
        if (!binding.members[i].type || restricted(binding.members[i].type) || member.stay_in_transport
            || member.kind == units::LandObjectKind::structure
            || member.locomotor.empty() || member.movement_class.empty()) return false;
        if (!member.unique_ground_unit.empty()
            && (!session_detail::land_mounted_pair(binding, i) || restricted(core::object_type_crc(member.type))))
            return false;
    }
    const auto plan = units::plan_land_company(company);
    return plan && plan->members.size() + (plan->forms_squads ? plan->squads.size() : plan->members.size())
        <= script_reference_member_limit;
}

const LandSessionContent::PadBodyBinding* land_console_structure(const LandSessionContent& land,
    const EconomyRules& economy, const DurabilityTable& durability, const AbilityTable& abilities,
    TypeId station, FactionId faction, TypeId type) {
    const auto* pad = economy.pads.point(station);
    const auto* menu = economy.menu(station, faction);
    const auto* health = durability.find(type);
    if (!type || !pad || !pad->build_pad || !menu || menu->station_producer || !health || health->max_hull.raw() <= 0
        || std::find(land.static_objects.begin(), land.static_objects.end(), station) == land.static_objects.end()
        || economy.campaign || economy.disabled_types.contains(station) || economy.disabled_types.contains(type)
        || economy.pads.point(type) || economy.pads.child(type) || economy.upgrade(type) || company_binding(land, type)
        || land.reinforcement.capacity(type) || land.reinforcement.point(type) || economy.stream(type)
        || economy.pads.replacement(type) || economy.pads.replacement(station)) return nullptr;
    for (const auto& binding : land.companies) {
        for (const auto& body : binding.members) if (body.type == type) return nullptr;
        for (const auto& member : binding.company.members)
            if (!member.unique_ground_unit.empty() && core::object_type_crc(member.type) == type) return nullptr;
    }
    // No implicit default actions, garrison rewards or income from a debug creation.
    const auto* actions = abilities.find(type);
    if ((actions && (!actions->abilities.empty() || std::any_of(actions->special.begin(), actions->special.end(),
                [](const auto& handler) { return !takes_blaster_damage(handler.kind); })
            || !actions->income_defaults.empty()
            || actions->dispatch_defaults_to_members || !actions->default_member_abilities.empty()))
        || std::any_of(land.starting_garrisons.begin(), land.starting_garrisons.end(),
            [type](const auto& entry) { return entry.type == type; })) return nullptr;
    const auto body = std::lower_bound(land.pad_bodies.begin(), land.pad_bodies.end(), station,
        [](const auto& row, TypeId key) { return row.type < key; });
    if (body == land.pad_bodies.end() || body->type != station) return nullptr;
    for (const auto& option : menu->options) {
        if (option.kind != BuildKind::structure || !option.available || economy.disabled_types.contains(option.type)) continue;
        const auto* child = economy.pads.child(option.type);
        const auto* site = durability.find(option.type);
        if (child && child->constructed == type && child->seconds && site && site->max_hull.raw() > 0) return &*body;
    }
    return nullptr;
}

// The original places any structure as a single object. Ours leaves out those whose services a free-standing debug copy
// would have to run: build pads, income, population or reinforcement points, commands and garrisons.
const LandSessionContent::PadBodyBinding* land_console_freestanding(const LandSessionContent& land,
    const EconomyRules& economy, const DurabilityTable& durability, const AbilityTable& abilities, TypeId type) {
    const auto body = std::lower_bound(land.console_structures.begin(), land.console_structures.end(), type,
        [](const auto& row, TypeId key) { return row.type < key; });
    if (body == land.console_structures.end() || body->type != type) return nullptr;
    const auto* health = durability.find(type);
    // A producing structure has a menu row and is placed like any other; its console copy cannot produce.
    const auto* point = economy.pads.point(type);
    if (!health || health->max_hull.raw() <= 0 || economy.campaign || economy.disabled_types.contains(type)
        || (point && point->build_pad) || economy.upgrade(type) || company_binding(land, type) || economy.stream(type)
        || economy.pads.replacement(type) || land.reinforcement.capacity(type) || land.reinforcement.point(type)) return nullptr;
    const auto* actions = abilities.find(type);
    // new_unit initializes automatic healing. Zero range services only the structure itself.
    const auto needs_service = [](const auto& handler) {
        // A block acts only when a shot lands (WRB-02).
        if (takes_blaster_damage(handler.kind)) return false;
        return handler.kind != SpecialAbilityKind::force_healing || handler.heal_range.raw() != 0
            || handler.heal_amount.raw() < 0 || !automatic_ability_style(handler.style, BattleDomain::land, true);
    };
    if ((actions && (!actions->abilities.empty() || std::any_of(actions->special.begin(), actions->special.end(), needs_service)
            || !actions->income_defaults.empty()
            || actions->dispatch_defaults_to_members || !actions->default_member_abilities.empty()))
        || std::any_of(land.starting_garrisons.begin(), land.starting_garrisons.end(),
            [type](const auto& entry) { return entry.type == type; })) return nullptr;
    return &*body;
}

// One typed debug command creates a single structure or places one company.
RejectReason TacticalSession::Impl::execute_land_spawn(const PlayerCommand& command, UnitStage& staged,
    EconomyStage& stage, Event& event) {
    const auto& create = std::get<ScriptCreateObjectPayload>(command.payload);
    const auto* binding = company_binding(land->content, create.type);
    const auto* player = economy.player(create.owner);
    const auto* owner = player_of(create.owner);
    const auto* issuer = player_of(command.key.player_id);
    const auto account = economy.player_at(command.key.player_id, command.key.tick);
    if (!player || !owner || !issuer || !owner->commandable() || !account || account->ai
        || (binding && !land_console_company(land->content, *binding, economy))) return RejectReason::cannot_produce;
    const auto population = binding ? binding->company.population_value.value_or(0) : 0;
    if (binding && population > land_company_room(create.owner, stage.shares, &staged)) return RejectReason::no_population_room;
    // Undeployed groups do not yet occupy the map. Do not take their slots or their remaining unit budget.
    for (const auto& landing : land->landings)
        if (landing.phase_of() != session_detail::LandLandingPhase::departing) return RejectReason::arriving;

    // References are reserved for the lifetime of the journal, even after death. The land command
    // pass has recorded the entire tick, so only consider keys before this order.
    for (const auto& prior : executed) {
        if (!(prior.key < command.key)) break;
        const auto* other = std::get_if<ScriptCreateObjectPayload>(&prior.payload);
        if (other && other->identity == create.identity) return RejectReason::cannot_produce;
    }
    for (const auto& [id, unit] : staged) {
        if (id >= stage.next_id || (unit.script_view && unit.script_view->identity >= create.identity
            && unit.script_view->identity - create.identity < script_reference_member_limit))
            return RejectReason::cannot_produce;
    }
    // The original's console faces what it places from the point toward the map origin, as Spawn_Unit does (SSU-06).
    // Ours does so for single objects; a company keeps its owner's reinforcement facing.
    const auto toward_origin = [&]() -> std::optional<Fixed> {
        const auto turn = math::atan2_turn(Fixed::from_raw(-create.position.y.raw()), Fixed::from_raw(-create.position.x.raw()));
        Fixed degrees{};
        if (!turn || !math::try_multiply(turn.value(), Fixed::from_raw(360 * Fixed::scale), degrees)) return std::nullopt;
        return degrees;
    };
    // RCC-031: the original's spawn has no fog test, so neither the typist nor the new owner has to see the point.
    const auto reserved = [&](EntityId id) {
        return land->bindings.contains(id) || land->requests.contains(id) || land->combat_state.targets.contains(id)
            || stage.shares.contains(id) || (!land->landed.empty() && id <= land->landed.back());
    };
    if (!binding) {
        EntityId selected{};
        UnitState entry;
        for (const auto& [id, pad] : stage.pads) {
            const auto parent = staged.find(id);
            if (parent == staged.end() || !land->static_roots.contains(id)) continue;
            const auto& root = parent->second.state;
            const auto* body = land_console_structure(land->content, economy, durability, abilities,
                root.type_id, owner->faction_id, create.type);
            if (!body || root.owner != create.owner || (parent->second.durability && parent->second.durability->hull.raw() <= 0)
                || !session_detail::land_site_intersects(root, *body, {create.position.x, create.position.y}).value_or(false))
                continue;
            if (selected || pad.contents_locked || pad.constructed || pad.under_construction || command.key.tick < pad.cooldown_until
                || std::any_of(stage.pad_requests.begin(), stage.pad_requests.end(),
                    [id](const auto& request) { return !request.units.empty() && request.units.front() == id; }))
                return RejectReason::cannot_produce;
            const auto position = session_detail::land_site_position(root, *economy.pads.point(root.type_id));
            const auto& terrain = land->occupancy.terrain();
            if (!position || !terrain.height_at(create.position.x, create.position.y) || !terrain.height_at(position->x, position->y))
                return RejectReason::invalid_position;
            // Apply the pad menu's proximity test to the same staged world.
            std::vector<CaptureCandidate> candidates;
            candidates.reserve(staged.size());
            for (const auto& [object, candidate] : staged)
                candidates.push_back({{object, candidate.state.owner, candidate.state.position},
                    candidate.state.type_id, !stage.arrivals.contains(object)});
            if (!pad_construction_allowed(*economy.pads.point(root.type_id), pad, create.owner, setup.players,
                    candidates, economy.pads, id, root.position)) return RejectReason::invalid_position;
            for (const auto& member : land->movement.members())
                if (session_detail::land_site_intersects(root, *body, member.position, member.profile.radius).value_or(true))
                    return RejectReason::invalid_position;
            selected = id;
            entry = UnitState{stage.next_id, create.type, create.owner, *position, root.rotation, {}};
        }
        const auto* open_ground = selected ? nullptr
            : land_console_freestanding(land->content, economy, durability, abilities, create.type);
        if (open_ground) {
            const auto heading = toward_origin();
            if (!heading) return RejectReason::invalid_position;
            const auto rotation = yaw_rotation(*heading);
            const auto ground = land->occupancy.terrain().height_at(create.position.x, create.position.y);
            if (!rotation || !ground) return RejectReason::invalid_position;
            entry = UnitState{stage.next_id, create.type, create.owner,
                {create.position.x, create.position.y, *ground}, rotation.value(), {}};
            // The original looks for free space nearby; ours refuses a blocked or occupied point. It places with no mover,
            // and its cell test (debug build) then admits a cell only when its derived
            // passability is within Clear: no movement class widens it, so cliffs, water and obstacles refuse.
            const auto& terrain = land->occupancy.terrain();
            const auto playable = terrain.playable_centre(create.position.x, create.position.y);
            if ((playable && !*playable) || !session_detail::land_site_passable(entry, *open_ground, land->occupancy,
                    land->content.clear_bit)) return RejectReason::invalid_position;
            for (const auto& member : land->movement.members())
                if (session_detail::land_site_intersects(entry, *open_ground, member.position, member.profile.radius)
                        .value_or(true)) return RejectReason::invalid_position;
            for (const auto& [id, root] : land->static_roots) {
                if (staged.find(id) == staged.end()) continue;
                const auto* other = session_detail::land_body_row(land->content, root.type_id);
                const auto taken = other ? session_detail::land_sites_overlap(entry, *open_ground, root, *other)
                    : session_detail::land_site_intersects(entry, *open_ground, {root.position.x, root.position.y});
                if (taken.value_or(true)) return RejectReason::invalid_position;
            }
        }
        if ((!selected && !open_ground) || !stage.next_id || stage.next_id >= script_creation_namespace - 1
            || reserved(stage.next_id)
            || !math::to_matrix(entry.rotation, entry.position)) return RejectReason::cannot_produce;
        auto total = staged.size();
        for (const auto& row : land->garrison_entries) total += row.second.hidden.size();
        if (total >= max_units) return RejectReason::no_population_room;
        if (!attribute_output(entry, command.issuing_seat)) return RejectReason::unit_not_controlled;
        auto unit = new_unit(entry, command.key.tick);
        if (!unit.durability) return RejectReason::cannot_produce;
        unit.script_view.emplace().identity = create.identity;

        // Same link as a completed paid child. Capture, collision and both death
        // paths consume this link. No debit, production event or sale entitlement.
        if (selected) {
            stage.pad_stage.touch(selected);
            auto& pad = stage.pads.at(selected);
            pad.constructed = entry.entity_id;
            pad.cooldown_start = pad.cooldown_until = 0;
        }
        land->bindings.emplace(entry.entity_id, std::pair{entry.type_id, entry.owner});
        land->static_roots.emplace(entry.entity_id, entry);
        land->dynamic_children.push_back(entry.entity_id);
        session_detail::land_exclude_from_production(*land, *this, entry, true);
        adjust_owned(entry, true);
        staged.emplace(entry.entity_id, std::move(unit));
        ++stage.next_id;
        event.unit = entry.entity_id;
        return RejectReason::none;
    }
    auto facing = player->reinforcement_yaw;
    if (binding->company.direct_object) {
        const auto heading = toward_origin();
        if (!heading) return RejectReason::invalid_position;
        facing = *heading;
    }
    const auto rotation = yaw_rotation(facing);
    if (!rotation) return RejectReason::invalid_position;
    const auto yaw = yaw_degrees(rotation.value());
    if (!yaw) return RejectReason::invalid_position;
    const math::Vec3 point{create.position.x, create.position.y, Fixed{}};
    const auto admitted = land_company_admission(*binding, create.owner, point, yaw.value(), staged, LandCompanyPlacement::direct);
    if (!admitted || !admitted.value()) return RejectReason::invalid_position;

    auto cursor = stage.next_id;
    if (!cursor || cursor >= script_creation_namespace) return RejectReason::cannot_produce;
    UnitState entry{cursor++, create.type, create.owner, point, rotation.value(), {}};
    if (!attribute_output(entry, {}, command.key.sequence)) return RejectReason::unit_not_controlled;
    auto moving = land->movement.checkpoint();
    const auto before = moving.members.size();
    LandSpawnFilter filter;
    filter.nearest_free = true;
    if (!session_detail::land_block_movers(*land, filter)) return RejectReason::invalid_position;
    std::vector<LiveUnit> added;
    std::vector<LandPathRequest> paths;
    if (!spawn_land_company(land->occupancy.terrain(), entry, *binding, moving, added, filter, cursor, &paths)
        || moving.members.size() != before + binding->members.size() || paths.empty()
        || added.size() != binding->members.size() + paths.size() || added.size() > script_reference_member_limit
        || cursor >= script_creation_namespace) return RejectReason::cannot_produce;
    // Pad collision is refreshed at the next movement phase. A second debug
    // order must already respect the pad a preceding creation occupied.
    for (const auto& [id, pad] : stage.pads) {
        if (!pad.constructed) continue;
        const auto child = staged.find(pad.constructed);
        if (child == staged.end() || !child->second.script_view || !is_land_console_spawn(child->second.script_view->identity))
            continue;
        const auto parent = staged.find(id);
        if (parent == staged.end()) continue;
        const auto& root = parent->second.state;
        const auto& rows = land->content.pad_bodies;
        const auto body = std::lower_bound(rows.begin(), rows.end(), root.type_id,
            [](const auto& row, TypeId type) { return row.type < type; });
        if (body == rows.end() || body->type != root.type_id) continue;
        for (auto i = before; i < moving.members.size(); ++i)
            if (session_detail::land_site_intersects(root, *body, moving.members[i].position, moving.members[i].profile.radius)
                    .value_or(true)) return RejectReason::invalid_position;
    }
    auto total = staged.size() + added.size();
    for (const auto& row : land->garrison_entries) total += row.second.hidden.size();
    if (total > max_units || land->landed.size() + added.size() > max_units) return RejectReason::no_population_room;
    std::sort(added.begin(), added.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
    std::sort(moving.members.begin(), moving.members.end(), [](const auto& a, const auto& b) { return a.object < b.object; });
    // The factory allocates a contiguous range including non-spatial passengers.
    // No arrival, request or share may already own any part of that range.
    for (auto id = stage.next_id; id < cursor; ++id)
        if (reserved(id)) return RejectReason::cannot_produce;
    for (const auto& unit : added) {
        if (!math::to_matrix(unit.state.rotation, unit.state.position)) return RejectReason::cannot_produce;
    }
    auto movement = LandMovement::from_checkpoint(std::move(moving), land->movement.pads());
    if (!movement) return RejectReason::cannot_produce;

    // No rejecting operations below. Keep the existing reference order (physical members, then
    // wrappers) independent of the order in which the factory emits its squads.
    // A carried hero advances the factory cursor only. It has no reference or share.
    const auto share = population_share(population, static_cast<std::uint32_t>(binding->members.size()));
    land->movement = std::move(*movement);
    for (const auto& path : paths) {
        land->requests.emplace(path.entity, path);
        land->combat_state.targets.emplace(path.entity, std::pair{invalid_entity_id, std::uint64_t{0}});
    }
    auto member_reference = create.identity;
    auto squad_reference = create.identity + binding->members.size();
    for (auto& unit : added) {
        const auto id = unit.state.entity_id;
        const bool wrapper = land->requests.contains(id);
        unit.script_view.emplace().identity = wrapper ? squad_reference++ : member_reference++;
        if (!wrapper && share > 0) stage.shares.emplace(id, PopulationShare{create.owner, share});
        land->bindings.emplace(id, std::pair{unit.state.type_id, create.owner});
        session_detail::land_exclude_from_production(*land, *this, unit.state, true);
        land->landed.push_back(id);
        adjust_owned(unit.state, true);
        staged.emplace(id, std::move(unit));
    }
    stage.next_id = cursor;
    event.unit = entry.entity_id;
    return RejectReason::none;
}

// LC-42..51: Reinforce on land. Refusals mirror the retail order: pool, cap, placement. The record charges the whole company
// until finalization transfers the charge to the surviving members.
core::Result<void> TacticalSession::Impl::execute_land_reinforcement(const PlayerCommand& command, const std::uint64_t tick,
    UnitStage& staged, EconomyStage& stage, PlayerEconomy& ledger, const EconomyPlayer& player, Event& event,
    std::vector<Event>& events) {
    using Void = core::Result<void>;
    const auto finish = [&](const RejectReason reason) {
        event.reason = reason;
        if (reason != RejectReason::none) event.kind = EventKind::order_rejected;
        events.push_back(event);
        return Void::success();
    };
    const auto issuer = command.key.player_id;
    const auto& reinforce = std::get<ReinforcePayload>(command.payload);
    const auto& rules = land->content.reinforcement;
    const auto* binding = company_binding(land->content, reinforce.type);
    if (!rules.enabled || binding == nullptr || economy.disabled_types.contains(reinforce.type))
        return finish(RejectReason::cannot_produce);
    if (outcome) return finish(RejectReason::battle_decided);
    if (std::binary_search(story_world.reinforcement_blocked.begin(), story_world.reinforcement_blocked.end(), issuer))
        return finish(RejectReason::cannot_produce); // WST-43
    auto pooled = ledger.pool.end();
    if (reinforce.pool_token == 0) {
        pooled = std::find(ledger.pool.begin(), ledger.pool.end(), reinforce.type);
    } else {
        const auto token = std::find(ledger.pool_tokens.begin(), ledger.pool_tokens.end(), reinforce.pool_token);
        if (token != ledger.pool_tokens.end()) {
            const auto index = static_cast<std::size_t>(token - ledger.pool_tokens.begin());
            if (index < ledger.pool.size() && ledger.pool[index] == reinforce.type)
                pooled = ledger.pool.begin() + static_cast<std::ptrdiff_t>(index);
        }
    }
    if (pooled == ledger.pool.end()) return finish(RejectReason::not_in_pool);
    const auto pool_index = static_cast<std::size_t>(pooled - ledger.pool.begin());
    const auto pool_token = pool_index < ledger.pool_tokens.size() ? ledger.pool_tokens[pool_index] : std::uint64_t{0};
    // LC-46..48: Is_Room_For_Reinforcements. The company's population rounds to a whole number.
    const std::int64_t population = binding->company.population_value.value_or(0);
    if (population > land_company_room(issuer, stage.shares, &staged)) {
        stage.cues.push_back({issuer, reinforce.type, tick, BattleEconomyCue::Kind::unit_cap});
        return finish(RejectReason::no_population_room);
    }
    // LC-42/43: the whole company or nothing. The landing point is on the plane; terrain height is read where members stand.
    const math::Vec3 point{reinforce.position.x, reinforce.position.y, Fixed{}};
    // Can_Land_Reinforcements always uses the player's reinforcement facing; the command's own facing is not read (LR-FACING).
    const auto yaw = player.reinforcement_yaw;
    const auto admitted = land_company_admission(*binding, issuer, point, yaw, staged);
    if (!admitted) return Void::failure(admitted.error());
    if (!admitted.value()) return finish(RejectReason::invalid_position);
    if (!units::plan_land_company(binding->company)) return finish(RejectReason::cannot_produce);
    LandLanding landing;
    landing.sequence = land->next_landing++;
    landing.owner = issuer; landing.company = reinforce.type; landing.position = point; landing.yaw = yaw;
    landing.created_frame = tick; landing.phase_frame = tick; landing.pool_token = pool_token; // LR5-05: waiting, start recorded
    landing.seat = command.origin == CommandOrigin::seat ? command.issuing_seat : SeatId{};
    // LC-105 (G-14): landing a company of a type the player's free garrison still has pending takes that entry and makes the
    // landed objects part of the free garrison. The pool entry the refill timer added is the one consumed here (LG-FREEREF).
    for (auto& garrison : free_garrisons) {
        if (garrison.setup.player != issuer) continue;
        const auto entry = std::find(garrison.pending.begin(), garrison.pending.end(), reinforce.type);
        if (entry == garrison.pending.end()) break;
        garrison.pending.erase(entry);
        landing.garrison = true;
        break;
    }
    land->landings.push_back(landing);
    ledger.pool_controllers.erase(pool_token);
    if (pool_index < ledger.pool_tokens.size())
        ledger.pool_tokens.erase(ledger.pool_tokens.begin() + static_cast<std::ptrdiff_t>(pool_index));
    ledger.pool.erase(pooled);
    ++ledger.pool_version;
    // Project consistency (WPR-33/61): moving a pool entry cannot free its slot or
    // invalidate a prerequisite. Carry that one contribution until the first group.
    const LandProductionIndex::Key key{issuer, reinforce.type};
    ++land->transfers.counts[key];
    // The staged ledgers are a position-preserving copy. Compare only the public
    // pool revision on interruption, independent of other transfers in this batch.
    const auto account = static_cast<std::size_t>(&ledger - stage.ledgers.data());
    auto& admission = land->admissions[key];
    admission.pool_version = ledgers[account].pool_version;
    ++admission.count;
    return finish(RejectReason::none);
}

namespace {
// LC-53: riders are appended in boarding order. The entry map is ordered by entrant id.
std::optional<PlayerId> resident_capture_owner(const session_detail::LandSession& land, const UnitState& point) {
    if (point.contained.empty()) return std::nullopt;
    const auto* data = session_detail::land_garrison_data(land, point.type_id);
    if (!data || !data->structure) return std::nullopt;
    const auto* entry = land.garrison_hiding(point.contained.front().entity_id);
    if (!entry || entry->host != point.entity_id) return std::nullopt;
    const auto* entrant = session_detail::land_live_unit(entry->hidden, entry->entrant);
    if (!entrant) return std::nullopt;
    return entrant->state.owner;
}
}

// LC-52/53: the four-frame service visits points in order and collects outside bodies only on demand.
core::Result<void> session_detail::Tick::land_capture(std::vector<LiveUnit>& survivors, std::vector<Event>& events) {
    auto& pads = impl_->pad_stage.values;
    if ((tick + 1) % 4 != 0 || pads.empty()) return core::Result<void>::success();
    const auto& rules = impl_->land->content.reinforcement;
    const auto neutral = impl_->economy.pads.neutral;
    const auto find = [&](const EntityId id) -> LiveUnit* {
        const auto found = std::lower_bound(survivors.begin(), survivors.end(), id,
            [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
        return found != survivors.end() && found->state.entity_id == id ? &*found : nullptr;
    };
    std::vector<CaptureCandidate> bodies;
    std::vector<CaptureCandidate> near;
    for (auto& [id, state] : pads) {
        if (state.under_construction != invalid_entity_id || state.constructed != invalid_entity_id) continue;
        auto* point = find(id);
        if (point == nullptr || (point->durability && point->durability->hull.raw() <= 0)) continue;
        if (point->script_view && point->script_view->capture_disable_count != 0) continue; // SCP-01
        const auto* profile = impl_->economy.pads.point(point->state.type_id);
        if (profile == nullptr || !profile->captures) continue;
        // LC-52: a single land battle opens capture after Land_Capture_Allowed_Countdown_Seconds, except a neutral point.
        if (!rules.multiplayer && tick < rules.capture_countdown_frames && point->state.owner != neutral) continue;
        const auto resident = resident_capture_owner(*impl_->land, point->state);
        if (!resident && bodies.empty()) {
            bodies.reserve(survivors.size());
            // LC-01: squad command wrappers are not physical bodies; their members carry influence.
            std::vector<EntityId> wrappers;
            for (const auto& squad : impl_->land->movement.squads()) wrappers.push_back(squad.object);
            std::sort(wrappers.begin(), wrappers.end());
            for (const auto& unit : survivors)
                if (!(unit.script_view && is_land_console_spawn(unit.script_view->identity))
                    && !std::binary_search(wrappers.begin(), wrappers.end(), unit.state.entity_id))
                    bodies.push_back({SpaceBody{unit.state.entity_id, unit.state.owner, unit.state.position}, unit.state.type_id,
                        !unit.durability || unit.durability->hull.raw() > 0});
        }
        if (!resident) {
            near.clear();
            for (const auto& candidate : bodies)
                if (within_range(point->state.position, candidate.body.position, profile->radius, RangeMetric::spatial)) near.push_back(candidate);
        }
        auto next = state;
        const auto& adjustments = impl_->command_ledger.capture_adjustments;
        const auto owner = resident
            ? detail::advance_capture(*profile, next, point->state.owner, *resident, adjustments)
            : service_capture(*profile, next, point->state.owner, neutral, impl_->setup.players, near,
                impl_->economy.pads, id, point->state.position, adjustments);
        // BA-L-04: an owned point starts to turn neutral, also when the change completes in this one service.
        if (state.progress.raw() == 0 && point->state.owner != neutral && next.target == neutral)
            land_notices_.push_back({LandNotice::Kind::point_contested, point->state.owner, point->state.type_id, 0});
        if (next != state) { impl_->pad_stage.touch(id); state = next; }
        if (owner == point->state.owner) continue;
        const auto before = point->state;
        std::map<EntityId, TypeId> containers;
        for (const auto& account : staging_->ledgers.value()) for (const auto& held : account.completed)
            if (const auto* host = find(held.station)) containers.emplace(held.station, host->state.type_id);
        std::vector<CombatBonuses> categories(impl_->bonus_categories.size());
        const auto bonuses = impl_->command_bonuses_for(*point, impl_->command_ledger, staging_->ledgers.value(), containers,
            categories, nullptr, true, owner);
        if (const auto changed = impl_->transfer_owner(*point, owner, bonuses); !changed) return core::Result<void>::failure(changed.error());
        track_victory_change(&before, &point->state, true);
        events.push_back(Event{tick, EventKind::pad_captured, owner, before.owner, id});
        if (const auto root = impl_->land->static_roots.find(id); root != impl_->land->static_roots.end()) root->second.owner = owner;
        if (const auto bound = impl_->land->bindings.find(id); bound != impl_->land->bindings.end()) bound->second.second = owner;
    }
    return core::Result<void>::success();
}

// WGT-104..107 (legacy #3231). Each spawner is visited every 30 frames from a synchronized 0..29 frame phase. Its type's share is
// drawn once over the spawners of that type the first time any of them is visited unset. An enabled spawner whose next-spawn frame
// is due creates the missing individuals (or, in pack mode, a new pack once none it created survives), then waits the delay.
// An individual takes the spawner's owner, a facing and a type drawn from the list (the last entry only on the top draw), and
// up to 10 spots in the radius square (pack members: 50 around the first one) clipped to the map; it records the spawner's position and
// allowed distance.
template <class Place>
core::Result<void> session_detail::Tick::indigenous_spawners(std::vector<LiveUnit>& live, const Place& place) {
    auto& land = *impl_->land;
    const auto& rows = land.content;
    const auto seed = impl_->setup.seed;
    const auto alive = [&](const EntityId id) { return land_live_unit(live, id) != nullptr || land.garrison_hiding(id) != nullptr; };
    std::vector<std::pair<EntityId, TypeId>> spawners;
    for (const auto& unit : live)
        if (rows.indigenous_spawner(unit.state.type_id)) spawners.emplace_back(unit.state.entity_id, unit.state.type_id);
    const auto standing = [&](const EntityId id) {
        return std::any_of(spawners.begin(), spawners.end(), [id](const auto& row) { return row.first == id; });
    };
    // A destroyed spawner leaves the distribution; a dead individual leaves its spawner's survivors and its home record.
    std::erase_if(land.ongoing_effects, [&](const auto& effect) {
        if (const auto* record = std::get_if<LandIndigenousSpawner>(&effect)) return !standing(record->spawner);
        const auto* home = std::get_if<LandIndigenousHome>(&effect);
        return home && !alive(home->unit);
    });
    for (auto& effect : land.ongoing_effects)
        if (auto* record = std::get_if<LandIndigenousSpawner>(&effect))
            std::erase_if(record->units, [&](const EntityId id) { return !alive(id); });
    std::map<EntityId, CombatRandom> randoms;
    const auto random_of = [&](const EntityId id) -> CombatRandom& {
        return randoms.try_emplace(id, seed, tick, id, land_indigenous_slot).first->second;
    };
    for (const auto& standing_row : spawners) {
        const auto id = standing_row.first;
        const bool known = std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(), [id](const auto& effect) {
            const auto* record = std::get_if<LandIndigenousSpawner>(&effect);
            return record && record->spawner == id;
        });
        if (known) continue;
        LandIndigenousSpawner record;
        record.spawner = id;
        record.next_service = tick + random_of(id).uniform(0, static_cast<std::uint32_t>(land_indigenous_interval - 1));
        record.next_spawn = tick;
        land.ongoing_effects.emplace_back(std::move(record));
    }
    const auto record_at = [&](const std::size_t index) { return std::get_if<LandIndigenousSpawner>(&land.ongoing_effects[index]); };
    const auto type_of = [&](const EntityId id) {
        return std::find_if(spawners.begin(), spawners.end(), [id](const auto& row) { return row.first == id; })->second;
    };
    const auto unit_fraction = [](CombatRandom& random) { return (random.symmetric_raw(Fixed::scale) + Fixed::scale) / 2; };
    // The share: a negative chance is none, above one it is a percentage clamped to [0, 1]; the wanted count truncates.
    const auto distribute = [&](const TypeId type, const Fixed chance, CombatRandom& random) {
        std::vector<std::size_t> inactive;
        std::size_t active = 0;
        for (std::size_t i = 0; i < land.ongoing_effects.size(); ++i) {
            auto* record = record_at(i);
            if (!record || type_of(record->spawner) != type) continue;
            if (record->share == LandSpawnShare::unset) record->share = LandSpawnShare::off;
            if (record->share == LandSpawnShare::on) ++active;
            else inactive.push_back(i);
        }
        std::int64_t share = std::max<std::int64_t>(chance.raw(), 0);
        if (share > Fixed::scale) share = std::clamp<std::int64_t>(share / 100, 0, Fixed::scale);
        const auto total = static_cast<std::int64_t>(active + inactive.size());
        const auto wanted = total * share / Fixed::scale; // a spawner count times at most one
        for (auto missing = wanted - static_cast<std::int64_t>(active); missing > 0 && !inactive.empty(); --missing) {
            const auto pick = random.uniform(0, static_cast<std::uint32_t>(inactive.size() - 1));
            record_at(inactive[pick])->share = LandSpawnShare::on;
            inactive.erase(inactive.begin() + pick);
        }
    };
    const auto map = land.occupancy.terrain().map_bounds() ? land.occupancy.terrain().map_bounds()
                                                            : land.occupancy.terrain().playable_bounds();
    std::vector<LandIndigenousHome> homes;
    // One individual; none when the type entry is unbound, no spot takes it, or the battle cannot hold it.
    const auto spawn = [&](const LandSessionContent::IndigenousSpawner& row, const UnitState& spawner, CombatRandom& random,
                           const std::optional<math::Vec3> around) -> core::Result<std::optional<math::Vec3>> {
        using Found = core::Result<std::optional<math::Vec3>>;
        const auto facing_x = unit_fraction(random);
        const auto facing_y = unit_fraction(random);
        if (row.units.empty()) return Found::success(std::nullopt);
        const auto top = static_cast<std::int64_t>(row.units.size() - 1);
        const auto pick = static_cast<std::size_t>(unit_fraction(random) * top / Fixed::scale);
        const auto* binding = row.units[pick] ? company_binding(rows, row.units[pick]) : nullptr;
        if (!binding) return Found::success(std::nullopt);
        const auto turn = math::atan2_turn(Fixed::from_raw(facing_y), Fixed::from_raw(facing_x));
        Fixed yaw{};
        if (turn && !math::try_multiply(turn.value(), Fixed::from_raw(360 * Fixed::scale), yaw)) yaw = Fixed{};
        const auto centre = around ? *around : spawner.position;
        const auto radius = around ? Fixed::from_raw(50 * Fixed::scale) : row.radius;
        for (int attempt = 0; attempt < 10; ++attempt) {
            Fixed dx{}, dy{};
            math::Vec3 spot{{}, {}, centre.z};
            if (!math::try_multiply(Fixed::from_raw(random.symmetric_raw(Fixed::scale)), radius, dx)
                || !math::try_multiply(Fixed::from_raw(random.symmetric_raw(Fixed::scale)), radius, dy)
                || !math::try_add(centre.x, dx, spot.x) || !math::try_add(centre.y, dy, spot.y))
                return Found::success(std::nullopt);
            if (map) {
                spot.x = std::clamp(spot.x, map->min_x, map->max_x);
                spot.y = std::clamp(spot.y, map->min_y, map->max_y);
            }
            auto placed = place(*binding, *binding, spawner.owner, spot, yaw, nullptr);
            if (!placed) return Found::failure(placed.error());
            const auto& result = placed.value();
            if (result.failure) {
                if (result.reason == RejectReason::invalid_position) continue;
                return Found::success(std::nullopt);
            }
            const auto& members = land.movement.members();
            const auto body = std::find_if(members.begin(), members.end(), [&](const auto& member) {
                return land.movement.squads()[member.squad].object == result.first;
            });
            if (body == members.end()) return Found::success(std::nullopt);
            const auto id = body->object;
            homes.push_back({id, spawner.position, row.leash});
            const auto* created = land_live_unit(live, id);
            return Found::success(created ? std::optional{created->state.position} : std::optional{spot});
        }
        return Found::success(std::nullopt);
    };
    for (std::size_t i = 0; i < land.ongoing_effects.size(); ++i) {
        auto* record = record_at(i);
        if (!record || tick < record->next_service) continue;
        record->next_service = tick + land_indigenous_interval;
        const auto id = record->spawner;
        const auto type = type_of(id);
        const auto& row = *rows.indigenous_spawner(type);
        auto& random = random_of(id);
        if (record->share == LandSpawnShare::unset) distribute(type, row.chance, random);
        record = record_at(i);
        if (record->share != LandSpawnShare::on || tick < record->next_spawn) continue;
        const auto spawner = land_live_unit(live, id)->state;
        std::vector<EntityId> created;
        const auto track = [&](const std::size_t before) {
            for (auto it = homes.begin() + static_cast<std::ptrdiff_t>(before); it != homes.end(); ++it) created.push_back(it->unit);
        };
        if (row.packs) {
            if (!record->units.empty()) continue;
            const auto before = homes.size();
            auto leader = spawn(row, spawner, random, std::nullopt);
            if (!leader) return core::Result<void>::failure(leader.error());
            if (leader.value()) {
                const auto members = std::clamp<std::int64_t>(row.quantity, 1, static_cast<std::int64_t>(max_units));
                for (std::int64_t member = 1; member < members; ++member)
                    if (auto made = spawn(row, spawner, random, leader.value()); !made) return core::Result<void>::failure(made.error());
            }
            track(before);
        } else {
            const auto quantity = std::min<std::int64_t>(row.quantity, static_cast<std::int64_t>(max_units));
            if (static_cast<std::int64_t>(record->units.size()) >= quantity) continue;
            const auto before = homes.size();
            for (auto missing = quantity - static_cast<std::int64_t>(record->units.size()); missing > 0; --missing)
                if (auto made = spawn(row, spawner, random, std::nullopt); !made) return core::Result<void>::failure(made.error());
            track(before);
        }
        record = record_at(i);
        for (const auto unit : created) record->units.insert(std::upper_bound(record->units.begin(), record->units.end(), unit), unit);
        record->next_spawn = tick + row.delay_frames;
    }
    for (auto& home : homes) land.ongoing_effects.emplace_back(std::move(home));
    return core::Result<void>::success();
}

// LC-51, LR5-05..18 (#6219): the landing handler of every transport in flight, in landing order (so one transport's phase change is
// visible to the next one's overlap gate in the same frame). A transport waits for the player's reinforcement delay (equality
// passes) and for no overlapping landing transport, descends for the length of the model's landing clip (strictly above 98 percent
// ends it), then holds 2 s x (1 + modifiers) before each group and once more before finalizing; each hold creates the next group
// (one entry, or a team chunk) locked and unselectable; finalization hands the population over, unlocks the objects and reports
// them unloaded; the takeoff clip then ends the record. A model without a clip skips that phase (LR5-05 fallback).
core::Result<void> session_detail::Tick::land_reinforcements(std::vector<LiveUnit>& live, std::vector<Event>& events,
    std::vector<core::Diagnostic>& diagnostics) {
    auto& land = *impl_->land;
    const bool decided = impl_->outcome || pending_outcome_;
    const auto sockets = [&](TypeId type, TypeId company) -> const LandPayloadProfile::Ropes* {
        const auto* row = impl_->abilities.find(type);
        const auto slot = row ? ability_slot(*row, AbilityKind::deploy_troopers) : std::nullopt;
        if (!slot) return nullptr;
        const auto& data = row->abilities[*slot].land_payload;
        return data && data->object == company && data->ropes ? &*data->ropes : nullptr;
    };
    const auto lookup = [&](EntityId id) -> const LiveUnit* {
        if (const auto* body = land_live_unit(live, id)) return body;
        const auto* hidden = land.garrison_hiding(id);
        return hidden ? land_live_unit(land.garrison_entries.at(hidden->entrant).hidden, id) : nullptr;
    };
    // LR11-06: combat has committed losses. A garrisoned team still belongs to the carrier.
    std::erase_if(land.ongoing_effects, [&](const auto& effect) {
        if (const auto* drop = std::get_if<LandTroopDrop>(&effect)) {
            // A capture can replace the walker type. A bribe can detach
            // either end of the deployment. Cancel before another wave or save.
            const auto* carrier = land_live_unit(live, drop->carrier);
            if (decided || !carrier || tick - drop->started >= LandTroopDrop::finished
                || !sockets(carrier->state.type_id, drop->company)) return true;
            const auto* squad = drop->squad ? lookup(drop->squad) : nullptr;
            return squad && (squad->state.owner != carrier->state.owner || squad->state.type_id != drop->company);
        }
        const auto* team = std::get_if<LandDeployment>(&effect);
        if (!team) return false;
        const auto* carrier = lookup(team->carrier);
        const auto* squad = lookup(team->squad);
        return !carrier || !squad || carrier->state.owner != squad->state.owner;
    });
    // A decision cancels every pending release, including timers due on this tick.
    const auto release_due = [&](const LandOngoingEffect& item) {
        const auto* charge = std::get_if<LandCharge>(&item);
        return charge && ((!charge->host && (charge->kind == AbilityKind::none || charge->kind == AbilityKind::proximity_mines))
            || charge->kind == AbilityKind::deploy_troopers || charge->kind == AbilityKind::summon)
            && (decided || charge->deadline <= tick);
    };
    // First visible detached sample is the height of TROOPDROP frame
    // 13. The original drops 3.9 world units per tick until touchdown.
    for (const auto& effect : land.ongoing_effects) {
        const auto* drop = std::get_if<LandTroopDrop>(&effect);
        if (!drop || !drop->squad) continue;
        const auto elapsed = tick - drop->started;
        const auto start = elapsed >= LandTroopDrop::third ? LandTroopDrop::third :
            elapsed >= LandTroopDrop::second ? LandTroopDrop::second : LandTroopDrop::first;
        if (elapsed < start + 14 || elapsed >= start + 20) continue;
        const auto* carrier = land_live_unit(live, drop->carrier);
        const auto* ropes = carrier ? sockets(carrier->state.type_id, drop->company) : nullptr;
        if (!ropes) continue;
        const auto fall = Fixed::from_ratio(39 * static_cast<std::int64_t>(elapsed - start - 14), 10).value();
        for (std::size_t n = 0; n < drop->riders.size(); ++n) {
            auto* rider = land_live_unit(live, drop->riders[n]);
            if (!rider) continue;
            const auto& rope = (*ropes)[n];
            if (elapsed == start + 14) {
                const auto point = land.movement.release_rider(drop->riders[n],
                    start == LandTroopDrop::first ? rope.first : rope.held, {rope.release.x, rope.release.y});
                if (point) {
                    rider->state.position.x = point->x;
                    rider->state.position.y = point->y;
                }
            }
            Fixed z, height;
            if (math::try_subtract(rope.release.z, fall, height)
                && math::try_add(carrier->state.position.z, height, z))
                rider->state.position.z = std::max(rider->state.position.z, z);
        }
    }
    const auto descent = [&](const LandOngoingEffect& item) -> std::optional<std::size_t> {
        const auto* drop = std::get_if<LandTroopDrop>(&item);
        if (!drop) return {};
        switch (tick - drop->started) {
        case LandTroopDrop::first: return 0;
        case LandTroopDrop::second: return 3;
        case LandTroopDrop::third: return 6;
        default: return {};
        }
    };
    const bool deliveries = !land.landings.empty() || !land_rewards_.empty()
        || std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(),
            [&](const auto& effect) { return descent(effect).has_value(); })
        || std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(), release_due);
    if (!deliveries && land.content.indigenous_spawners.empty()) return core::Result<void>::success();
    if (deliveries) land.admissions.clear(); // The ledger now includes every accepted pool debit.
    const auto& rules = land.content.reinforcement;
    const auto warn = [&](const std::string& text) {
        diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected, "land reinforcement " + text, {}, core::Severity::warning));
    };
    // LR5-15..17: hands over the objects that were created and still live: population shares, free-garrison registration, the
    // controller the output would have had, and the unloaded notification. Objects that died meanwhile leave the pending list.
    const auto finalize_deployed = [&](LandLanding& landing, const LandCompanyBinding& binding) {
        const auto members = land.movement.members();
        const auto garrison = std::find_if(impl_->free_garrisons.begin(), impl_->free_garrisons.end(),
            [&](const auto& row) { return landing.garrison && row.setup.player == landing.owner; });
        // Population handoff: each created member carries the company population over the company's member count.
        const auto share = population_share(binding.company.population_value.value_or(0),
            static_cast<std::uint32_t>(binding.company.members.size()));
        const auto* account = impl_->economy.player(landing.owner);
        const bool ai_purchase = !impl_->economy.campaign && account && account->ai;
        UnitState controller;
        for (const auto id : landing.deployed) {
            // G-05: a squad can finish entering a host during the unload hold. Its wrapper and
            // members survive in the host's roster and return to movement only on exit.
            auto* unit = land_live_unit(live, id);
            const auto* hidden = unit ? nullptr : land.garrison_hiding(id);
            if (hidden) unit = land_live_unit(land.garrison_entries.at(hidden->entrant).hidden, id);
            if (!unit) continue;
            if (controller.entity_id == invalid_entity_id) {
                controller = UnitState{id, binding.type, landing.owner};
                if (!impl_->attribute_output(controller, landing.seat, landing.pool_token))
                    warn("has no eligible controller at its finalize step");
            }
            unit->state.control = controller.control; unit->state.controller_seat = controller.controller_seat;
            // WLAI-24: publish one purchase on the surviving roots and bodies together,
            // including an incomplete company. Its physical types stay unchanged.
            if (ai_purchase && unit->state.owner == landing.owner) unit->state.purchase_token = landing.pool_token;
            // LC-105: wrappers receive control too, but only physical members carry shares and garrison registrations.
            if (hidden) {
                if (id == hidden->entrant) continue;
            } else {
                const auto member = std::lower_bound(members.begin(), members.end(), id,
                    [](const auto& row, EntityId key) { return row.object < key; });
                if (member == members.end() || member->object != id) continue;
            }
            // LC-48: a member that changed sides during the unload hold counts for its present owner.
            if (share > 0) impl_->shares.emplace(id, PopulationShare{unit->state.owner, share});
            if (garrison != impl_->free_garrisons.end())
                garrison->registered.insert(std::upper_bound(garrison->registered.begin(), garrison->registered.end(), id), id);
        }
        landing.deployed.clear();
        if (controller.entity_id != invalid_entity_id)
            events.push_back(Event{tick, EventKind::reinforcement_unloaded, landing.owner, landing.sequence, controller.entity_id});
    };
    // LR-OUTCOME: a decided battle (or one deciding this frame) creates no further group and refunds nothing; a waiting transport
    // does not keep a side alive and its company never lands into a decided battle. Objects already deployed are finalized
    // (LR5-17: unlocked, registered, reported) and the records end with the battle.
    if (decided) {
        std::erase_if(land.ongoing_effects, release_due);
        for (auto& landing : land.landings) {
            if (landing.next_group == 0)
                land.transfers.change({landing.owner, landing.company}, false, land.movement.state().tick);
            if (landing.deployed.empty()) continue;
            if (const auto* binding = company_binding(land.content, landing.company)) finalize_deployed(landing, *binding);
        }
        land.landings.clear();
        return core::Result<void>::success();
    }
    core::tick_profile::Scope profile("serial.tactical.land-reinforce");
    const auto& terrain = *land.occupancy.terrain_handle();
    // LR5-11, WLEN-57: a transport creates one locked group. A script releases a whole
    // company with immediate control. Both use the same occupancy, roster and bonus rules.
    struct CompanyPlacement {
        const char* failure;
        RejectReason reason;
        EntityId first;
        std::array<EntityId, 3> riders{};
    };
    using Placement = core::Result<CompanyPlacement>;
    std::size_t hidden = 0;
    for (const auto& row : land.garrison_entries) hidden += row.second.hidden.size();
    // LR5-10/23: the deployment cards that count for a player. A source counts while its seller stands on the buyer's side.
    const auto held_deployments = [&](const PlayerId owner, const auto& visit) {
        for (const auto& account : impl_->ledgers) for (const auto& held : account.completed) {
            if (held.script_identity) continue;
            const auto* row = impl_->economy.deploy_upgrade(held.type);
            if (!row || (row->all_allies ? !impl_->allied(account.player, owner) : account.player != owner)) continue;
            const auto holder = std::lower_bound(live.begin(), live.end(), held.station,
                [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
            if (holder == live.end() || holder->state.entity_id != held.station
                || (holder->durability && holder->durability->hull.raw() <= 0)
                || !impl_->allied(account.player, holder->state.owner)) continue;
            visit(*row);
        }
    };
    const auto place = [&](const LandCompanyBinding& whole, const LandCompanyBinding& part, PlayerId owner,
                           math::Vec3 position, Fixed yaw, LandLanding* transport,
                           std::optional<std::size_t> begin = {}, EntityId join = {},
                           const LandPayloadProfile::Ropes* ropes = nullptr, EntityId carrier = {}) -> Placement {
        auto cursor = impl_->next_id;
        if (!cursor || cursor == std::numeric_limits<EntityId>::max())
            return Placement::success({"group has no identity left", RejectReason::cannot_produce, {}});
        std::optional<session_detail::LandUnloadRange> group;
        std::vector<LandSpawnSlot> slots;
        auto facing = yaw;
        if (transport) {
            // LR5-11: slicing the binding for the timer must not restart its layout.
            // Reconstruct from the saved pose so a restored hold uses the same slots.
            group = session_detail::land_unload_range(whole.company, transport->next_group);
            auto layout = land_company_placement_slots(whole, {position.x, position.y}, yaw, LandSlotUse::unload);
            if (!group || !layout || group->end > layout.value().size() || group->end - group->begin != part.members.size())
                return Placement::success({"invalid unload layout", RejectReason::invalid_position, {}});
            slots = std::move(layout.value());
            // LR5-12: every unit is created facing as the transport does, but a later squad faces its bearing from the drop
            // point. The original takes that bearing from the plain offset, so a later squad on the point faces heading zero.
            if (transport->next_group != 0 && group->begin < group->end && whole.company.members[group->begin].create_team) {
                const auto& slot = slots[group->begin];
                Fixed turned;
                if (slot.centre == math::Vec2{position.x, position.y}) facing = {};
                else if (!math::try_multiply(slot.bearing, Fixed::from_raw(360 * Fixed::scale), turned)
                    || !math::try_add(yaw, turned, facing))
                    return Placement::success({"group has an unusable facing", RejectReason::invalid_position, {}});
            }
        }
        const auto rotation = yaw_rotation(facing);
        if (!rotation) return Placement::success({"group has an unusable facing", RejectReason::invalid_position, {}});
        UnitState entry{cursor++, part.type, owner,
            {position.x, position.y, terrain.height_at(position.x, position.y).value_or(Fixed{})},
            rotation.value(), {}};
        if ((!transport || transport->next_group == 0)
            && !impl_->attribute_output(entry, transport ? transport->seat : SeatId{}, transport ? transport->pool_token : 0))
            return Placement::success({"has no eligible controller", RejectReason::unit_not_controlled, {}});
        if (transport) { entry.control = UnitControl::none; entry.controller_seat = {}; }
        auto moving = land.movement.checkpoint();
        const auto first_squad = moving.squads.size();
        const auto first_member = moving.members.size();
        EntityId direct_member{};
        std::vector<LiveUnit> added;
        LandSpawnFilter filter;
        filter.drop_begin = begin;
        filter.ropes = ropes;
        filter.join_squad = join;
        if (transport) {
            for (auto i = group->begin; i < group->end; ++i) filter.unload_slots.push_back(slots[i].position);
            if (group->begin < group->end) filter.squad_centre = slots[group->begin].centre;
            for (const auto& member : moving.members) {
                bool exact = false;
                auto spot = member.position;
                if (std::binary_search(transport->deployed.begin(), transport->deployed.end(), member.object)) {
                    // LR5-14: a peer still on its way counts where it is going to stand.
                    const auto& squad = moving.squads[member.squad];
                    if (const auto request = land.requests.find(squad.object); request != land.requests.end()) spot = request->second.end;
                    exact = squad.has_formation;
                    for (std::size_t i = 0; !exact && i < group->begin; ++i)
                        // A peer left at the transport does not push the next group off its slots either.
                        exact = (spot == slots[i].position || spot == math::Vec2{position.x, position.y})
                            && member.source == whole.company.members[i];
                }
                (exact ? filter.exact_peers : filter.bodies).push_back({spot, member.profile.radius});
            }
        } else {
            for (const auto& member : moving.members) {
                // Consecutive groups occupy the same attachment points under
                // the carrier. Other units and the terrain still constrain them.
                if (ropes && (member.object == carrier || moving.squads[member.squad].object == join)) continue;
                filter.bodies.push_back({member.position, member.profile.radius});
            }
        }
        const char* failure = nullptr;
        RejectReason why = RejectReason::invalid_position;
        bool identity_exhausted = false;
        if (auto created = impl_->spawn_land_company(terrain, entry, part, moving, added, filter, cursor,
                nullptr, &identity_exhausted); !created) {
            failure = "group could not be created";
            // WLEN-57: a release can run out of identities inside the company. Keep the LR-REFUND transport reason.
            if (!transport && identity_exhausted) why = RejectReason::cannot_produce;
        } else if (added.empty()) failure = "group created no member";
        else if (live.size() + hidden + added.size() > max_units || land.landed.size() + added.size() > max_units) {
            failure = "group exceeds the unit budget";
            why = RejectReason::no_population_room;
        } else {
            // LC-31: the order off a transport counts as a move, also for a unit that ends it where it stands.
            if (transport) for (auto i = first_member; i < moving.members.size(); ++i) ++moving.members[i].progress;
            // Capture the new link before the member sort. Credit only after the group joins live.
            if (whole.company.direct_object && moving.squads.size() == first_squad + 1
                && moving.members.size() == first_member + 1 && moving.members.back().squad == first_squad
                && moving.squads.back().object == entry.entity_id)
                direct_member = moving.members.back().object;
            std::sort(moving.members.begin(), moving.members.end(), [](const auto& a, const auto& b) { return a.object < b.object; });
            auto movement = LandMovement::from_checkpoint(std::move(moving), land.movement.pads()); // LE-OCCUPY: the pad bodies stay
            if (!movement) failure = "group produced an invalid roster";
            else land.movement = std::move(*movement);
        }
        if (failure != nullptr) {
            // Spawn also installs path and targeting rows before the provisional roster passes the budget check.
            // Discard those rows with the group so a checkpoint cannot retain a squad that never deployed.
            for (const auto& unit : added) {
                land.requests.erase(unit.state.entity_id);
                land.combat_state.targets.erase(unit.state.entity_id);
            }
            return Placement::success({failure, why, {}});
        }
        impl_->next_id = cursor;
        // LR5-22..24: only what a transport unloads is easier to hurt for a while, from its creation. The card spares squads;
        // a lone unit never asks it.
        bool vulnerable = transport && impl_->economy.vulnerability_frames != 0 && impl_->economy.vulnerability.raw() != 0;
        if (vulnerable && group->begin < group->end && whole.company.members[group->begin].create_team)
            held_deployments(owner, [&](const CommandBonusProfile& row) { if (row.spares_landed_squads) vulnerable = false; });
        CompanyPlacement placement{nullptr, RejectReason::none, entry.entity_id};
        std::size_t next_rider = 0;
        for (auto& unit : added) {
            if (begin && unit.state.entity_id != entry.entity_id && next_rider < placement.riders.size())
                placement.riders[next_rider++] = unit.state.entity_id;
            // WPR-51: use the profile published by this frame's economy, including after restore.
            if (!impl_->bonus_categories.empty()) {
                const auto applied = impl_->apply_bonuses(unit, impl_->bonuses_for(unit, true), Impl::BonusAdjustment::gain);
                if (!applied) return Placement::failure(applied.error());
            }
            // The command wrapper has no health of its own and takes no hit.
            // The last frame counts: created in this one, it is still vulnerable in this one plus the duration.
            if (vulnerable && unit.durability) unit.arrival_vulnerable_until = tick + 2 + impl_->economy.vulnerability_frames;
            const auto id = unit.state.entity_id;
            land.bindings.emplace(id, std::pair{unit.state.type_id, unit.state.owner});
            land.landed.insert(std::upper_bound(land.landed.begin(), land.landed.end(), id), id);
            if (transport) transport->deployed.insert(std::upper_bound(transport->deployed.begin(), transport->deployed.end(), id), id);
            track_victory_change(nullptr, &unit.state, false);
        }
        live.insert(live.end(), std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
        std::sort(live.begin(), live.end(), [](const LiveUnit& a, const LiveUnit& b) { return a.state.entity_id < b.state.entity_id; });
        if (direct_member) land_record_direct(land, *impl_, whole, entry.entity_id, direct_member, live, true);
        // LR5-14 (#12885): the units walk from the transport to their spots, a squad as one body. A spot out of reach leaves
        // them at the transport.
        for (const auto& walk : filter.walks) {
            const auto squads = land.movement.squads();
            const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == walk.squad; });
            const auto request = land.requests.find(walk.squad);
            if (squad == squads.end() || request == land.requests.end()) continue;
            auto order = request->second;
            order.start = squad->position; order.end = walk.spot;
            if (order.start != order.end && squad->has_formation && !squad->generic_team) {
                math::Vec2 way;
                Fixed distance;
                if (!math::try_subtract(order.end.x, order.start.x, way.x) || !math::try_subtract(order.end.y, order.start.y, way.y)
                    || !math::try_length(way, distance) || distance <= land_squad_walk_minimum
                    || !session_detail::place_land_move(land, order, false, false)) order.end = order.start;
            }
            request->second = order;
            if (order.start != order.end)
                land.searches.emplace(walk.squad, LandPathService::begin(land.occupancy, land.arena, order));
        }
        return Placement::success(placement);
    };
    // UNVERIFIED: deployment uses the carrier's ground position and the same open-ground search as script releases.
    for (std::size_t i = 0; i < land.ongoing_effects.size(); ++i) {
        if (const auto begin = descent(land.ongoing_effects[i])) {
            auto& drop = std::get<LandTroopDrop>(land.ongoing_effects[i]);
            const auto* carrier = land_live_unit(live, drop.carrier);
            const auto* binding = company_binding(land.content, drop.company);
            if (!carrier || !binding) continue;
            const auto* team = land_live_unit(live, drop.squad);
            if (team && (team->state.owner != carrier->state.owner || team->state.type_id != drop.company)) continue;
            const auto join = team ? drop.squad : EntityId{};
            const auto yaw = yaw_degrees(carrier->state.rotation);
            if (!yaw) return core::Result<void>::failure(yaw.error());
            auto created = place(*binding, *binding, carrier->state.owner, carrier->state.position, yaw.value(), nullptr,
                begin, join, sockets(carrier->state.type_id, drop.company), drop.carrier);
            if (!created) return core::Result<void>::failure(created.error());
            drop.riders = created.value().riders;
            if (created.value().failure) warn(created.value().failure);
            else if (!join) {
                drop.squad = created.value().first;
                const LandDeployment entry{drop.carrier, drop.squad};
                land.ongoing_effects.emplace_back(entry);
            }
            continue;
        }
        if (!release_due(land.ongoing_effects[i])) continue;
        const auto charge = std::get<LandCharge>(land.ongoing_effects[i]);
        const auto* profile_row = impl_->abilities.find(charge.type);
        const auto slot = profile_row ? ability_slot(*profile_row, charge.kind) : std::nullopt;
        const bool attack = charge.kind == AbilityKind::none;
        if (!attack && (!slot || !profile_row->abilities[*slot].land_payload)) continue;
        if (attack && !land.content.spawn_attacks.contains(charge.type)) continue;
        const auto& data = attack ? land.content.spawn_attacks.at(charge.type) : *profile_row->abilities[*slot].land_payload;
        if (charge.kind == AbilityKind::proximity_mines) {
            // WLAB-70: the mine stands on the ground, faces zero and belongs to the caster's player. It neither moves nor
            // blocks. A charge that gets no body is dropped below.
            const auto id = impl_->next_id;
            if (!id || id == std::numeric_limits<EntityId>::max() || live.size() + hidden >= max_units) continue;
            UnitState state{id, data.object, charge.owner, {charge.point.x, charge.point.y,
                terrain.height_at(charge.point.x, charge.point.y).value_or(charge.point.z)}, math::identity_quat(), {}};
            const auto* caster = land_live_unit(live, charge.caster);
            if (!impl_->attribute_output(state, caster ? caster->state.controller_seat : SeatId{})) continue;
            auto mine = impl_->new_unit(state, tick);
            if (!mine.durability) continue;
            if (!impl_->bonus_categories.empty()) {
                const auto applied = impl_->apply_bonuses(mine, impl_->bonuses_for(mine, true), Impl::BonusAdjustment::gain);
                if (!applied) return applied;
            }
            impl_->next_id = id + 1;
            land.bindings.emplace(id, std::pair{state.type_id, state.owner});
            land.static_roots.emplace(id, state);
            land.dynamic_children.insert(std::upper_bound(land.dynamic_children.begin(), land.dynamic_children.end(), id), id);
            track_victory_change(nullptr, &mine.state, false);
            live.insert(std::upper_bound(live.begin(), live.end(), id,
                [](const EntityId key, const LiveUnit& row) { return key < row.state.entity_id; }), std::move(mine));
            auto& planted = std::get<LandCharge>(land.ongoing_effects[i]);
            planted.host = id;
            planted.point = {};
            continue;
        }
        const auto* binding = company_binding(land.content, data.object);
        if (!binding) continue;
        auto created = place(*binding, *binding, charge.owner, charge.point, {}, nullptr);
        if (!created) return core::Result<void>::failure(created.error());
        if (created.value().failure) {
            warn(created.value().failure);
            continue;
        }
        if (attack) {
            const auto member = std::find_if(land.movement.members().begin(), land.movement.members().end(), [&](const auto& row) {
                return land.movement.squads()[row.squad].object == created.value().first;
            });
            if (member != land.movement.members().end())
                land.ongoing_effects.emplace_back(LandCharge{charge.owner, charge.type, member->object, {},
                    ChargeTrigger::proximity, tick, tick, 0, data.trigger_radius, AbilityKind::none, charge.caster});
        }
        if (charge.kind == AbilityKind::summon) {
            land.ongoing_effects.emplace_back(LandSummon{charge.caster, created.value().first});
            // WLAB-85: the creature sounds, not its command wrapper.
            const auto body = std::ranges::find_if(land.movement.members(), [&](const auto& row) {
                return land.movement.squads()[row.squad].object == created.value().first;
            });
            const auto* creature = body == land.movement.members().end() ? nullptr : land_live_unit(live, body->object);
            if (creature) land.cues.push_back({tick, LandAbilityCue::Moment::summoned, charge.kind, charge.type, charge.caster,
                creature->state.entity_id, {}, creature->state.type_id, creature->state.owner, creature->state.position, 0});
        }
        if (charge.kind == AbilityKind::deploy_troopers)
            land.ongoing_effects.emplace_back(LandDeployment{charge.caster, created.value().first});
    }
    std::erase_if(land.ongoing_effects, release_due);
    if (!land.content.indigenous_spawners.empty())
        if (auto spawned = indigenous_spawners(live, place); !spawned) return spawned;
    for (std::size_t index = 0; index < land.landings.size();) {
        auto& landing = land.landings[index];
        const auto* binding = company_binding(land.content, landing.company);
        // LR-REFUND: a landing that cannot finish never aborts the match. The owner gets the bought company back in its pool
        // (new token, same seat), an order_rejected event names the reason, and a warning says why; its population charge
        // ends with the record. The record is erased: the caller continues without advancing.
        const auto refuse = [&](const char* reason, const RejectReason why) {
            warn(reason);
            // Refund writes the published pool directly, without waiting for a roster rebuild.
            if (landing.next_group == 0) land.transfers.remove({landing.owner, landing.company});
            auto& accounts = impl_->ledgers;
            const auto account = std::find_if(accounts.begin(), accounts.end(),
                [&](const PlayerEconomy& entry) { return entry.player == landing.owner; });
            if (account != accounts.end()) {
                const auto token = account->next_pool_token++;
                account->pool.push_back(landing.company);
                account->pool_tokens.push_back(token);
                if (landing.seat.value != 0) account->pool_controllers.emplace(token, landing.seat);
                ++account->pool_version;
                ++account->pool_additions;
                account->pool_addition_frame = tick;
            }
            // LC-105: a garrison landing that fails gives its pending entry back with the pool entry.
            if (landing.garrison) for (auto& garrison : impl_->free_garrisons) if (garrison.setup.player == landing.owner)
                garrison.pending.insert(garrison.pending.begin(), landing.company);
            Event rejected{tick, EventKind::order_rejected, landing.owner, landing.sequence};
            rejected.reason = why;
            events.push_back(rejected);
            land.landings.erase(land.landings.begin() + static_cast<std::ptrdiff_t>(index));
        };
        if (binding == nullptr) { refuse("has no company binding", RejectReason::cannot_produce); continue; }
        // LR5-10: 2 s x (1 + the owner's held modifiers), read when each wait is armed.
        // One entry per stacking category (the signed maximum, WBR-02), summed across categories.
        const auto unload_frames = [&]() -> std::uint32_t {
            std::map<std::uint32_t, math::Fixed> categories;
            held_deployments(landing.owner, [&](const CommandBonusProfile& row) {
                if (!row.deploy_delta.raw()) return;
                const auto [entry, added] = categories.emplace(row.bonus.stacking_category, row.deploy_delta);
                if (!added && entry->second < row.deploy_delta) entry->second = row.deploy_delta;
            });
            std::int64_t scale = math::Fixed::scale;
            for (const auto& [category, delta] : categories)
                scale = std::max<std::int64_t>(0, scale + delta.raw());
            return static_cast<std::uint32_t>(static_cast<std::int64_t>(rules.unload_frames) * scale / math::Fixed::scale);
        };
        const auto& data = binding->company.landing;
        const auto depart = [&] {
            finalize_deployed(landing, *binding);
            landing.phase = static_cast<std::uint8_t>(session_detail::LandLandingPhase::departing);
            landing.phase_frame = tick;
            if (session_detail::land_phase_frames(*binding, landing.phase_of()) == 0)
                land.landings.erase(land.landings.begin() + static_cast<std::ptrdiff_t>(index));
            else ++index;
        };
        // LR5-14: a lone unit's order off the transport carries the transport's heading, so it turns to that where its walk ended.
        if (landing.phase_of() == session_detail::LandLandingPhase::unloading) face_as_transport(land, live, landing);
        // LR5-06/07: waiting. The delay passes at equality; then no overlapping transport that is landing or unloading.
        if (landing.phase_of() == session_detail::LandLandingPhase::waiting && tick - landing.created_frame >= rules.delay_frames) {
            const bool blocked = std::any_of(land.landings.begin(), land.landings.end(), [&](const session_detail::LandLanding& other) {
                if (other.sequence == landing.sequence || other.phase_of() == session_detail::LandLandingPhase::waiting
                    || other.phase_of() == session_detail::LandLandingPhase::departing) return false;
                const auto* other_binding = company_binding(land.content, other.company);
                return other_binding != nullptr && landing_boxes_overlap(landing, data, other, other_binding->company.landing);
            });
            if (!blocked) { landing.phase = static_cast<std::uint8_t>(session_detail::LandLandingPhase::landing); landing.phase_frame = tick; }
        }
        // LR5-09: landing ends strictly above 98 percent of the clip; no clip ends it at once.
        if (landing.phase_of() == session_detail::LandLandingPhase::landing) {
            const auto length = session_detail::land_phase_frames(*binding, session_detail::LandLandingPhase::landing);
            if (length == 0 || static_cast<std::int64_t>(tick - landing.phase_frame) * 100 > static_cast<std::int64_t>(length) * landing_end_percent) {
                landing.phase = static_cast<std::uint8_t>(session_detail::LandLandingPhase::unloading);
                landing.phase_frame = tick;
                landing.hold_until = tick + unload_frames();
            }
        }
        if (landing.phase_of() == session_detail::LandLandingPhase::unloading && tick >= landing.hold_until) {
            const auto group = session_detail::land_unload_range(binding->company, landing.next_group);
            if (!group) { refuse("has no expansion plan", RejectReason::cannot_produce); continue; }
            if (group->begin != group->end) {
                // LR5-11/13/14: the next entry (or team chunk), created at the transport pose, locked and unselectable.
                landing.hold_until = tick + unload_frames(); // LR5-10: every deployment attempt rearms the hold
                // A group that cannot be deployed ends the unloading without advancing the cursor: nothing deployed refunds the
                // company at once (LR-REFUND), a partial company finalizes what exists (LR5-17).
                const auto fail_group = [&](const char* reason, const RejectReason why) {
                    if (landing.next_group == 0) { refuse(reason, why); return; }
                    warn(reason);
                    depart();
                };
                const auto placed = place(*binding, group_binding(*binding, *group), landing.owner, landing.position, landing.yaw, &landing);
                if (!placed) return core::Result<void>::failure(placed.error());
                if (placed.value().failure) {
                    fail_group(placed.value().failure, placed.value().reason);
                    continue;
                }
                if (landing.next_group == 0)
                    land.transfers.change({landing.owner, landing.company}, false, land.movement.state().tick);
                ++landing.next_group; // the cursor advances only on a deployed group
            } else {
                // LR5-15/16: the call after the last group finalizes. Objects that died meanwhile leave the pending list (LR5-17).
                if (landing.next_group == 0) { refuse("created no member", RejectReason::invalid_position); continue; }
                depart();
                continue;
            }
        }
        // LR5-18: the takeoff clip ends strictly above 98 percent (the dust ends above 50 percent, a presentation matter); no
        // clip ends it. The frame a transport starts departing is not also its last.
        if (landing.phase_of() == session_detail::LandLandingPhase::departing) {
            const auto length = session_detail::land_phase_frames(*binding, session_detail::LandLandingPhase::departing);
            if (length == 0 || (landing.phase_frame != tick
                    && static_cast<std::int64_t>(tick - landing.phase_frame) * 100 > static_cast<std::int64_t>(length) * departing_end_percent)) {
                land.landings.erase(land.landings.begin() + static_cast<std::ptrdiff_t>(index));
                continue;
            }
        }
        ++index;
    }
    // Consume rewards once after all transports. A terminal frame returned above.
    // No pool entry, pending transport, population share or free-garrison registration.
    for (const auto& reward : land_rewards_) {
        const auto sequence = land.next_landing++;
        const auto* binding = company_binding(land.content, reward.company);
        const auto placed = binding ? place(*binding, *binding, reward.owner, reward.position, {}, nullptr)
                                    : Placement::success({"has no company binding", RejectReason::cannot_produce, {}});
        if (!placed) return core::Result<void>::failure(placed.error());
        const auto& result = placed.value();
        if (result.failure) {
            warn(result.failure);
            Event rejected{tick, EventKind::order_rejected, reward.owner, sequence};
            rejected.reason = result.reason;
            events.push_back(rejected);
        } else {
            events.push_back(Event{tick, EventKind::reinforcement_unloaded, reward.owner, sequence, result.first});
        }
    }
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
