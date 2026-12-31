#pragma once

// Tactical implementation of the AI world boundary (WGA-01). Borrowed session
// and snapshot inputs are rebound by the manager before every script barrier.
#include "ai_engine.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "ai_mode.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>

namespace eawr::script::foc::detail {
// SOS-42: one row projection for completed publications and in-tick copies.
inline ViewUnit build_view_row(const tactical::UnitState& unit, const tactical::TacticalInstance* instance,
    math::Fixed damage_rate = {}, std::optional<math::Fixed> time_till_dead = {}, bool damage_tracking = false) {
    const auto fraction = [](math::Fixed part, math::Fixed whole) {
        if (whole.raw() <= 0) return LuaNumber(0);
        return numeric::from_fixed(part) / numeric::from_fixed(whole);
    };
    ViewUnit entry;
    entry.id = unit.entity_id;
    entry.type = unit.type_id;
    entry.purchase_type = tactical::purchase_identity(unit);
    entry.purchase_token = unit.purchase_token;
    entry.owner = unit.owner;
    entry.position = unit.position;
    entry.rotation = unit.rotation;
    entry.order = unit.order.kind;
    entry.order_target = unit.order.target;
    entry.order_issued = unit.order.issued_tick;
    entry.damage_tracking = damage_tracking;
    if (instance != nullptr) {
        entry.team = instance->team;
        entry.visible_to = instance->visible_to;
        entry.abilities = instance->abilities;
        entry.planetary_weapon = instance->planetary_weapon;
        entry.ai_excluded = instance->script_ai_excluded;
        entry.arrival_exit = instance->arrival_exit;
        entry.in_tractor_beam = instance->in_tractor_beam;
        entry.ion_stunned = instance->ion_stun_frames > 0;
        if (const auto& durability = instance->durability) {
            entry.hull = durability->hull;
            entry.max_hull = durability->max_hull;
            entry.health = fraction(durability->hull, durability->max_hull);
            entry.max_shields = durability->max_shields;
            if (durability->shields && durability->max_shields) {
                entry.shield = fraction(*durability->shields, *durability->max_shields);
            }
            entry.engines_online = durability->engines_online;
            entry.hardpoint_destroyed.reserve(durability->hardpoints.size());
            entry.hardpoint_health.reserve(durability->hardpoints.size());
            for (const auto& hardpoint : durability->hardpoints) {
                entry.hardpoint_destroyed.push_back(hardpoint.state == tactical::HardpointState::destroyed);
                entry.hardpoint_health.emplace_back(hardpoint.health, hardpoint.max_health);
            }
            entry.damage_rate = damage_rate;
            entry.time_till_dead = time_till_dead;
        }
    }
    return entry;
}

// BHR-01/BHR-07: the setup's map hint objects and its other map objects that are no unit as hidden view rows, built once
// per host. A row is derived from the setup alone (no simulation state, never saved or hashed): owned by no player (player
// id 0 is the "none" value throughout, seats start at 1), fully visible, kept out of the AI's selection. An entry with no
// position is a physical object and has no row. Null when there is no row.
inline std::shared_ptr<const std::vector<ViewUnit>> build_hint_rows(const AiSetup& setup) {
    std::vector<ViewUnit> rows;
    std::vector<const AiHintObject*> objects;
    for (const AiHintObject& object : setup.hint_objects) objects.push_back(&object);
    for (const AiHintObject& object : setup.map_objects) objects.push_back(&object); // BHR-07
    for (const AiHintObject* entry : objects) {
        const AiHintObject& object = *entry;
        if (!object.position || !is_hint_object(object.entity)) continue;
        ViewUnit row;
        row.id = object.entity;
        row.type = object.type;
        row.position = *object.position;
        row.rotation = object.rotation;
        row.visible_to = ~std::uint64_t{};
        row.ai_excluded = true;
        rows.push_back(std::move(row));
    }
    if (rows.empty()) return nullptr;
    std::sort(rows.begin(), rows.end(), [](const ViewUnit& left, const ViewUnit& right) { return left.id < right.id; });
    return std::make_shared<const std::vector<ViewUnit>>(std::move(rows));
}

// #10843: the original creates the Spawn_Effect of an invulnerability or heal delivery as an object attached to each
// recipient, so a script finds it (Find_First_Object) and searches from it. Rows like the hint rows, at the recipient's
// position and owner, derived from the published deliveries; a newer delivery has the higher id.
inline void add_status_rows(WorldView& view, const std::span<const tactical::AbilitySpawnState> spawns,
    const std::map<tactical::TypeId, tactical::TypeId>& types) {
    std::vector<ViewUnit> rows;
    for (const auto& spawn : spawns) {
        const auto type = types.find(spawn.type);
        if (type == types.end()) continue;
        for (const auto& recipient : spawn.recipients) {
            if ((recipient.expires & tactical::status_particle_entry) == 0) continue;
            const ViewUnit* host = view.find(recipient.target);
            if (host == nullptr) continue;
            constexpr sim::EntityId low = (sim::EntityId{1} << 20U) - 1U;
            ViewUnit row;
            row.id = status_object_namespace | ((spawn.id & low) << 20U) | (recipient.target & low);
            row.type = type->second;
            row.owner = host->owner;
            row.position = host->position;
            row.rotation = host->rotation;
            row.visible_to = ~std::uint64_t{};
            row.ai_excluded = true;
            rows.push_back(std::move(row));
        }
    }
    if (rows.empty()) return;
    if (view.hint_rows) rows.insert(rows.end(), view.hint_rows->begin(), view.hint_rows->end());
    std::sort(rows.begin(), rows.end(), [](const ViewUnit& left, const ViewUnit& right) { return left.id < right.id; });
    view.hint_rows = std::make_shared<const std::vector<ViewUnit>>(std::move(rows));
}

// One spare per tactical host. Evaluator memos and other readers may retain a publication
// across multiple barriers. Only its last owner's release can recycle the two large arrays.
// Every publication has a fresh identity and fresh metadata, even on a failed preparation.
class TacticalViewBuffers final {
    struct Spare {
        std::mutex mutex;
        std::vector<ViewUnit> units;
        std::vector<tactical::CaptureCandidate> candidates;
    };
    struct Publication {
        WorldView view;
        std::weak_ptr<Spare> owner;
        explicit Publication(const std::shared_ptr<Spare>& spare) : owner(spare) {
            const std::lock_guard lock(spare->mutex);
            view.units.swap(spare->units);
            view.capture_candidates.swap(spare->candidates);
        }
        ~Publication() {
            if (const auto spare = owner.lock()) {
                // A reader may release on another thread. Never destroy rows while holding the lock.
                const std::lock_guard lock(spare->mutex);
                if (view.units.capacity() > spare->units.capacity()) {
                    view.units.swap(spare->units);
                    view.capture_candidates.swap(spare->candidates);
                }
            }
        }
    };
    std::shared_ptr<Spare> spare_ = std::make_shared<Spare>();

public:
    [[nodiscard]] std::shared_ptr<WorldView> acquire() const {
        auto publication = std::make_shared<Publication>(spare_);
        return {publication, &publication->view};
    }
};

// The existing worker phases replace whole rows, including every optional field, in
// disjoint slots. Keep their size between writes and leave room for the hidden tail
// up front so appending it cannot relocate all the freshly filled physical rows.
inline void size_view_rows(WorldView& view, std::size_t physical, std::size_t hidden) {
    if (view.units.capacity() < physical + hidden) {
        view.units.clear();
        view.units.reserve(std::max(physical + hidden, view.units.capacity() + view.units.capacity() / 2));
    }
    view.units.resize(physical);
    view.capture_candidates.resize(physical);
}

inline std::shared_ptr<const WorldView> build_view(const tactical::TacticalSession& world, const tactical::TacticalSnapshot& snapshot,
    const sim::PartitionExecutor* executor = nullptr,
    std::shared_ptr<const std::vector<ViewUnit>> hint_rows = nullptr, const TacticalViewBuffers* buffers = nullptr,
    const std::map<tactical::TypeId, tactical::TypeId>* status_types = nullptr) {
    auto view = buffers ? buffers->acquire() : std::make_shared<WorldView>();
    view->hint_rows = std::move(hint_rows);
    view->tick = world.completed_tick();
    const auto snapshot_players = snapshot.players();
    for (std::size_t index = 0; index < snapshot_players.size(); ++index) {
        view->players.push_back(ViewPlayer{snapshot_players[index].player_id, snapshot_players[index].team_id, index});
    }
    // Published instances and live containers already have ascending identities.
    // Prepare only the member join and formation values; no per-tick node maps.
    const auto instances = snapshot.instances();
    const auto squadrons = world.squadrons();
    using Member = std::pair<sim::EntityId, std::size_t>;
    std::array<std::vector<Member>, sim::tick_partition_count> member_rows;
    struct FormationView { sim::EntityId target{}; bool moving{}; bool escort_underway{}; bool combat_cell{}; };
    std::vector<std::optional<FormationView>> formations(squadrons.size());
    // The current publication supplies identities even if the requested snapshot
    // omits an instance. Read each exact live state in its own worker output row.
    const auto completed = world.snapshot();
    const auto units = completed->instances();
    const sim::InlineExecutor inline_executor;
    // Fixed work threshold, independent of wall time or worker count.
    constexpr std::size_t parallel_view_rows = 256;
    const auto& preparation_executor = executor && units.size() >= parallel_view_rows
        ? *executor : static_cast<const sim::PartitionExecutor&>(inline_executor);
    if (!squadrons.empty()) {
        const auto indexed = preparation_executor.execute_phase("ai-world-view",
            sim::tick_partition_count, [&](const std::size_t partition) {
            auto& members = member_rows[partition];
            const auto range = sim::partition_range(partition, squadrons.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& squadron = squadrons[index];
                if (const auto* state = world.find_squadron_state(squadron.container)) {
                    std::optional<tactical::UnitState> leader;
                    for (const auto member : squadron.members) if ((leader = world.unit_state(member))) break;
                    formations[index] = FormationView{state->target, state->mode == tactical::SquadronMode::move,
                        tactical::escort_underway(*state, leader ? &leader->position : nullptr), state->cell.has_value()};
                }
                for (const auto member : squadron.members) members.emplace_back(member, index);
            }
            // The original emplace retained the first container for a repeated member.
            std::stable_sort(members.begin(), members.end(),
                [](const Member& left, const Member& right) { return left.first < right.first; });
        });
        if (!indexed) throw std::runtime_error("AI world view preparation failed: " + indexed.error().message);
    }
    // Ordered balanced merge of the already sorted partition runs. Equal keys keep
    // container/input order, exactly as the preceding first-emplace map did.
    std::array<std::size_t, sim::tick_partition_count + 1> offsets{};
    for (std::size_t index = 0; index < member_rows.size(); ++index)
        offsets[index + 1] = offsets[index] + member_rows[index].size();
    std::vector<Member> craft;
    craft.reserve(offsets.back());
    for (const auto& row : member_rows) craft.insert(craft.end(), row.begin(), row.end());
    for (std::size_t width = 1; !craft.empty() && width < member_rows.size(); width *= 2) {
        for (std::size_t first = 0; first < member_rows.size(); first += width * 2) {
            const auto middle = std::min(first + width, member_rows.size());
            const auto last = std::min(first + width * 2, member_rows.size());
            std::inplace_merge(craft.begin() + static_cast<std::ptrdiff_t>(offsets[first]),
                craft.begin() + static_cast<std::ptrdiff_t>(offsets[middle]),
                craft.begin() + static_cast<std::ptrdiff_t>(offsets[last]),
                [](const Member& left, const Member& right) { return left.first < right.first; });
        }
    }
    const bool tsw_gate_open = world.tsw_gate_open();
    std::size_t hidden = 0;
    for (const auto& account : world.ledgers()) for (const auto& held : account.completed)
        if (held.script_identity != 0) ++hidden;
    size_view_rows(*view, units.size(), hidden);
    const bool same_publication = completed.get() == &snapshot;
    std::vector<std::vector<tactical::CarriedObject>> carried(units.size());
    const auto prepared = preparation_executor.execute_phase("ai-world-view",
        sim::tick_partition_count, [&](const std::size_t partition) {
      const auto range = sim::partition_range(partition, units.size());
      for (auto index = range.begin; index < range.end; ++index) {
        const auto current_unit = world.unit_state(units[index].entity_id);
        if (!current_unit) throw std::runtime_error("AI world view identity is not live");
        const tactical::UnitState& unit = *current_unit;
        // The usual completed snapshot already has the matching row. Callers may also
        // supply a sparse or different snapshot; its own fields (or defaults) still win.
        const auto instance = same_publication ? instances.begin() + static_cast<std::ptrdiff_t>(index)
            : std::lower_bound(instances.begin(), instances.end(), unit.entity_id,
                [](const tactical::TacticalInstance& row, sim::EntityId id) { return row.entity_id < id; });
        const auto* published = instance != instances.end() && instance->entity_id == unit.entity_id ? &*instance : nullptr;
        const auto* profile = published ? world.durability().find(unit.type_id) : nullptr;
        // Read in place: the weapons, hardpoints and path nodes of every unit are not copied for the few fields used here.
        const auto components = world.unit_components(unit.entity_id);
        const auto* health = profile && profile->damage_tracking ? components.durability : nullptr;
        auto entry = build_view_row(unit, published, health ? health->damage_rate : math::Fixed{},
            health ? tactical::time_to_death(*profile, *health) : std::nullopt, profile && profile->damage_tracking);
        const auto squadron = std::lower_bound(squadrons.begin(), squadrons.end(), unit.entity_id,
            [](const tactical::Squadron& row, sim::EntityId id) { return row.container < id; });
        if (squadron != squadrons.end() && squadron->container == unit.entity_id) {
            entry.container = true;
            entry.members = squadron->members;
        }
        const auto member = std::lower_bound(craft.begin(), craft.end(), unit.entity_id,
            [](const Member& row, sim::EntityId id) { return row.first < id; });
        // WHE-SQ-02: a lone flyer is the one member of its own flight group; only a member of another object's group is
        // a squadron craft (FH-13).
        if (member != craft.end() && member->first == unit.entity_id && squadrons[member->second].container != unit.entity_id) {
            entry.craft = true;
            entry.squadron = squadrons[member->second].container;
        }
        if (components.combat != nullptr) entry.attack_target = components.combat->attack_target;
        if (const auto* combat_profile = world.combat().find(unit.type_id); combat_profile && combat_profile->tactical_super_weapon) {
            TswView row;
            row.gate_open = tsw_gate_open;
            if (const auto record = world.tsw_state(unit.entity_id)) {
                row.active = true;
                row.phase = record->phase;
            }
            entry.tsw = row;
        }
        if (components.motion != nullptr) entry.moving = components.motion->kind != tactical::MotionKind::none;
        // EX-57: team members cannot join formations independently. Use admitted
        // motion profiles, rather than an XML locomotor declaration on a skipped type.
        entry.can_move = !entry.craft && (world.motion().find(unit.type_id) != nullptr
            || (entry.container && world.motion().squadrons.find_squadron(unit.type_id) != nullptr));
        if (const auto* ability = world.abilities().find(unit.type_id)) {
            if (components.abilities != nullptr)
                entry.order_locked = tactical::ability_movement_disabled(*ability, *components.abilities);
            entry.can_move = entry.can_move && !entry.order_locked;
        }
        // FH-23: a squadron (and its craft) reports the formation target before a weapon
        // target. Its container travels through the formation, without a ship motion state.
        const auto formation_owner = entry.craft ? squadrons.begin() + static_cast<std::ptrdiff_t>(member->second) : squadron;
        if (formation_owner != squadrons.end() && formation_owner->container == (entry.craft ? entry.squadron : entry.id)) {
            const auto& formation = formations[static_cast<std::size_t>(formation_owner - squadrons.begin())];
            if (formation) {
                entry.formation_target = formation->target;
                entry.formation_moving = formation->moving;
                entry.escort_underway = formation->escort_underway;
                entry.combat_cell = formation->combat_cell;
            }
        }
        if (!unit.contained.empty()) carried[index] = unit.contained;
        view->units[index] = std::move(entry);
        view->capture_candidates[index] = {{unit.entity_id, unit.owner, unit.position}, unit.type_id,
            !world.arrivals().contains(unit.entity_id)};
      }
    });
    if (!prepared) throw std::runtime_error("AI world view preparation failed: " + prepared.error().message);
    // LR5-14: exclude locked roots and members from both freestore paths. Visit
    // only pending IDs, once per publication, before the hidden rows are appended.
    if (world.domain() == tactical::BattleDomain::land && !world.economy().campaign) {
        std::size_t transport = 0;
        while (const auto deployed = world.land_pending_deployment(transport++)) {
            for (const auto id : *deployed) {
                const auto row = std::lower_bound(view->units.begin(), view->units.end(), id,
                    [](const ViewUnit& unit, sim::EntityId key) { return unit.id < key; });
                if (row != view->units.end() && row->id == id) row->ai_excluded = true;
            }
        }
    }
    // The carried passengers (and a company's members), with their transport's owner and visibility. EX-63: each stays where
    // it was taken in (held_at), or for one the setup already carries, at its transport's setup position; a member where
    // its company is.
    const auto& setup_units = world.initial_setup().units;
    for (std::size_t index = 0; index < carried.size(); ++index) {
        if (carried[index].empty()) continue;
        const auto& transport = view->units[index];
        const auto placed = std::find_if(setup_units.begin(), setup_units.end(),
            [&](const tactical::UnitState& unit) { return unit.entity_id == transport.id; });
        const auto setup_position = placed != setup_units.end() ? placed->position : transport.position;
        const auto add = [&](auto&& self, const std::vector<tactical::CarriedObject>& objects, sim::EntityId company,
            const sim::math::Vec3& around) -> void {
            for (std::size_t order = 0; order < objects.size(); ++order) {
                const auto& object = objects[order];
                const auto held = object.held_at.value_or(around);
                ViewUnit row;
                row.id = object.entity_id; row.type = object.type_id; row.owner = transport.owner; row.team = transport.team;
                row.position = held; row.rotation = transport.rotation; row.visible_to = transport.visible_to;
                row.carrier = transport.id;
                row.company = company;
                row.carried_order = static_cast<std::uint32_t>(order);
                view->passengers.push_back(std::move(row));
                self(self, object.members, object.entity_id, held);
            }
        };
        add(add, carried[index], sim::EntityId{}, setup_position);
    }
    // FH-26: a garrisoned land squad stays a valid object. Its members are its host's carried objects above; the squad
    // itself gets a row here, and all of them keep their own owner (an ally's host can hold them).
    if (const auto residents = world.land_garrison_residents(); !residents.empty()) {
        const auto units_end = view->units.end();
        for (std::size_t index = 0; index < residents.size(); ++index) {
            const auto& resident = residents[index];
            const auto holder = std::lower_bound(view->units.begin(), units_end, resident.host,
                [](const ViewUnit& unit, const sim::EntityId id) { return unit.id < id; });
            if (holder == units_end || holder->id != resident.host) continue;
            const auto* player = view->player(resident.owner);
            const auto team = player != nullptr ? player->team : holder->team;
            for (auto& row : view->passengers) {
                if (std::find(resident.members.begin(), resident.members.end(), row.id) == resident.members.end()) continue;
                row.owner = resident.owner; row.team = team;
            }
            ViewUnit row;
            row.id = resident.entrant; row.type = resident.type; row.owner = resident.owner; row.team = team;
            row.position = resident.position; row.rotation = holder->rotation; row.visible_to = holder->visible_to;
            row.carrier = resident.host;
            row.garrisoned = true;
            row.carried_order = static_cast<std::uint32_t>(residents.size() - index); // the last boarded is listed first
            view->passengers.push_back(std::move(row));
        }
    }
    std::sort(view->passengers.begin(), view->passengers.end(), [](const ViewUnit& left, const ViewUnit& right) { return left.id < right.id; });
    // SSU-03: the small hidden-upgrade list supplies Lua references; no extra live-entity pass.
    const auto physical_rows = view->units.size();
    for (const auto& account : world.ledgers()) for (const auto& held : account.completed) {
        if (held.script_identity == 0) continue;
        ViewUnit entry;
        entry.id = held.script_identity;
        entry.script_object_id = held.object;
        entry.type = held.type;
        entry.owner = account.player;
        entry.position = held.script_position;
        view->units.push_back(std::move(entry));
    }
    std::sort(view->units.begin() + static_cast<std::ptrdiff_t>(physical_rows), view->units.end(),
        [](const ViewUnit& left, const ViewUnit& right) { return left.id < right.id; });
    view->script_objects = view->units.size() - physical_rows;
    view->script_references = world.script_references();
    view->physical_references.reserve(view->script_references.size());
    for (const auto& [reference, physical] : view->script_references) view->physical_references.emplace_back(physical, reference);
    std::sort(view->physical_references.begin(), view->physical_references.end());
    apply_team_health(*view);
    if (status_types && !status_types->empty()) add_status_rows(*view, snapshot.ability_spawns(), *status_types);
    return view;
}

inline std::shared_ptr<const WorldView> build_turn_view(const sim::PartitionExecutor& executor,
    const tactical::ObjectTurnView& turn, const WorldView& previous, const TacticalViewBuffers* buffers = nullptr) {
    auto view = buffers ? buffers->acquire() : std::make_shared<WorldView>();
    view->tick = turn.tick;
    view->players = previous.players;
    view->passengers = previous.passengers;
    for (auto& player : view->players) {
        const auto wallet = std::lower_bound(turn.wallets.begin(), turn.wallets.end(), player.id,
            [](const tactical::ObjectTurnWallet& row, const tactical::PlayerId id) { return row.player < id; });
        const bool found = wallet != turn.wallets.end() && wallet->player == player.id;
        player.turn_credits = found ? wallet->credits : math::Fixed{};
        player.turn_tech_level = found ? wallet->tech_level : 0U;
    }
    size_view_rows(*view, turn.rows.size(), previous.script_objects);
    const auto prepared = executor.execute_phase("ai-world-view", sim::tick_partition_count,
        [&](const std::size_t partition) {
            const auto range = sim::partition_range(partition, turn.rows.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& row = turn.rows[index];
                auto entry = build_view_row(row.state, &row.published, row.damage_rate, row.time_till_dead, row.damage_tracking);
                entry.attack_target = row.attack_target;
                entry.moving = row.moving;
                entry.formation_target = row.formation_target;
                entry.formation_moving = row.formation_moving;
                entry.escort_underway = row.escort_underway;
                entry.combat_cell = row.combat_cell;
                entry.container = row.container;
                entry.members = row.members;
                entry.craft = row.squadron_parent != 0 && row.squadron_parent != row.state.entity_id; // WHE-SQ-02
                entry.squadron = entry.craft ? row.squadron_parent : sim::invalid_entity_id;
                entry.proximity_bounds = row.proximity_bounds;
                view->units[index] = std::move(entry);
                view->capture_candidates[index] = {{row.state.entity_id, row.state.owner, row.state.position},
                    row.state.type_id, !row.arriving};
            }
        });
    if (!prepared) throw std::runtime_error("object turn view preparation failed: " + prepared.error().message);
    view->script_objects = previous.script_objects;
    view->script_references = previous.script_references;
    view->physical_references = previous.physical_references;
    view->hint_rows = previous.hint_rows;
    const auto first_script = previous.units.end() - static_cast<std::ptrdiff_t>(previous.script_objects);
    view->units.insert(view->units.end(), first_script, previous.units.end());
    apply_team_health(*view);
    return view;
}

} // namespace eawr::script::foc::detail

namespace eawr::script::foc::ai {

class TacticalWorld final : public World {
public:
    explicit TacticalWorld(const Host& host) : host_(host) {}
    struct Evaluator;
    std::shared_ptr<const WorldView> view() const override { return host_.view; }
    bool available() const noexcept override { return host_.world != nullptr; }
    std::uint64_t completed_tick() const noexcept override { return host_.view ? host_.view->tick : 0; }
    std::optional<Real> perception(const Engine&, const Equation&, const Context&, AiRandom&) const override;
    Context goal_context(const PlayerAi&, const Target*) const override;
    bool target_matches(tactical::PlayerId, const std::set<std::string>&, const Target*) const override;
    std::vector<Target> targets(const Engine&, const PlayerAi&) const override;
    std::vector<Target> new_targets(const Engine& engine) const override {
        std::vector<Target> result;
        for (const auto& unit : host_.view->units) {
            if (!object_target(unit) || engine.target_of_object(unit.id) != nullptr) continue;
            Target target; target.object = unit.id; target.name = "OBJECT_" + std::to_string(unit.id);
            result.push_back(std::move(target));
        }
        return result;
    }
    bool target_alive(const Target& target) const override {
        return target.object == 0 || host_.view->find(target.object) != nullptr;
    }
    std::string_view goal_mode() const noexcept override { return ai::ai_mode(host_.setup.domain).goal_mode; }
    std::span<const tactical::Player> players() const noexcept override {
        return host_.world ? host_.world->players() : std::span<const tactical::Player>{};
    }
    const tactical::EconomyRules& economy() const noexcept override {
        static const tactical::EconomyRules empty;
        return host_.world ? host_.world->economy() : empty;
    }
    const tactical::EconomyView* account(tactical::PlayerId id) const override {
        if (!host_.allow_dynamic_read()) return nullptr;
        if (host_.snapshot) for (const auto& entry : host_.snapshot->economy()) if (entry.player == id) return &entry;
        return nullptr;
    }
    const std::map<sim::EntityId, tactical::PadState>& pads() const noexcept override {
        static const std::map<sim::EntityId, tactical::PadState> empty;
        return host_.allow_dynamic_read() && host_.world ? host_.world->pads() : empty;
    }
    bool arriving(sim::EntityId id) const override { return host_.allow_dynamic_read() && host_.world && host_.world->arrivals().contains(id); }
    bool build_allowed(tactical::PlayerId player, sim::EntityId producer, tactical::TypeId type) const override {
        return host_.allow_dynamic_read() && host_.world && host_.world->build_allowed(player, producer, type);
    }
    const tactical::BuildOption* build_option(tactical::PlayerId player, sim::EntityId producer, tactical::TypeId type) const override {
        return host_.allow_dynamic_read() && host_.world ? host_.world->build_option(player, producer, type) : nullptr;
    }
    tactical::ProductionCounts production_counts(tactical::PlayerId player, tactical::TypeId type) const override {
        return host_.allow_dynamic_read() && host_.world ? host_.world->production_counts(player, type) : tactical::ProductionCounts{};
    }
    bool construction_allowed(tactical::PlayerId player, sim::EntityId id) const override {
        if (!host_.allow_dynamic_read()) return false;
        const auto state = pads().find(id);
        const auto* unit = host_.view ? host_.view->find(id) : nullptr;
        const auto* profile = unit ? economy().pads.point(unit->type) : nullptr;
        return profile && state != pads().end() && tactical::pad_construction_allowed(*profile, state->second,
            player, players(), host_.view->capture_candidates, economy().pads, id, unit->position);
    }
    bool constructing_for(sim::EntityId id, tactical::PlayerId player) const override {
        if (!host_.allow_dynamic_read() || !host_.world) return false;
        const auto found = host_.world->construction().find(id);
        return found != host_.world->construction().end() && found->second.builder == player;
    }
    sim::EntityId next_entity_id() const noexcept override { return host_.allow_dynamic_read() && host_.world ? host_.world->next_entity_id() : 0; }
    std::optional<ReinforcementResult> reinforcement_search_result(tactical::PlayerId player, std::uint64_t token) const override {
        if (host_.allow_dynamic_read() && host_.world) if (const auto result = host_.world->reinforcement_search_result(player, token))
            return ReinforcementResult{result->next_attempt, result->candidates, result->nanoseconds};
        return std::nullopt;
    }
    std::span<const tactical::Event> events() const noexcept override {
        return host_.allow_dynamic_read() && host_.snapshot ? host_.snapshot->events() : std::span<const tactical::Event>{};
    }
    std::span<const tactical::CombatEvent> combat_events() const noexcept override {
        return host_.allow_dynamic_read() && host_.snapshot ? host_.snapshot->combat_events() : std::span<const tactical::CombatEvent>{};
    }
private:
    static std::int64_t ceiling(Real value) {
        const auto whole = truncate(value);
        return real(whole) < value ? whole + 1 : whole;
    }
    static Real clamp_to(Real value, Real low, Real high) {
        return value < low ? low : (high < value ? high : value);
    }
    // GS-10 / WLAI-04: an object is a goal target of its mode when its type has that mode's evaluator flag. On land the
    // flag comes from every table the land start binds, not only the AI's type registry.
    [[nodiscard]] bool object_target(const ViewUnit& unit) const {
        if (unit.planetary_weapon) return false;
        if (host_.setup.domain == tactical::BattleDomain::land)
            return std::binary_search(host_.setup.land_evaluator_types.begin(), host_.setup.land_evaluator_types.end(), unit.type);
        const auto* type = host_.type(unit.type);
        return type != nullptr && type->space_evaluator;
    }
    const Host& host_;
};

inline Context TacticalWorld::goal_context(const PlayerAi& player, const Target* target) const {
    Context context;
    context.player = player.player;
    context.target = target;
    if (player.enemy_chosen) context.enemy = player.enemy;
    for (const AiPlayer& other : host_.setup.players) {
        if (!player.enemy_chosen && !context.enemy && host_.enemy(player.player, other.player)) context.enemy = other.player;
        if (!context.human && !other.neutral && (!host_.setup.perception.campaign_game || other.human)
            && !host_.ai(other.player)) context.human = other.player;
    }
    return context;
}

inline bool TacticalWorld::target_matches(tactical::PlayerId player, const std::set<std::string>& flags, const Target* target) const {
    if (target == nullptr) return false;
    if (target->object == 0) return flags.contains("TACTICAL_LOCATION");
    const ViewUnit* unit = host_.view->find(target->object);
    if (unit == nullptr) return false;
    const AiType* type = host_.type(unit->type);
    // WNO-13: either authored persistent-state flag bypasses this forced object-fog gate.
    if (!(type != nullptr && (type->initial_state_visible_under_fow || type->last_state_visible_under_fow)) &&
        detail::object_fogged(*host_.view, *unit, player, never_fogged(type))) return false;
    const bool allied = unit->owner != 0 && host_.players.contains(unit->owner) && !host_.neutral(unit->owner) &&
        host_.allied(player, unit->owner);
    // GS-11: an object with a locomotor is a unit; any other object (a star base has none) is a build pad when it is
    // one (capture ownership alone does not make one) and otherwise a structure.
    const bool still = type != nullptr && (type->star_base || (!type->locomotor && !type->moves));
    if (still && type->build_pad) return flags.contains(allied ? "FRIENDLY_BUILD_PAD" : "ENEMY_BUILD_PAD");
    // GS-11a: then an object with a positive reinforcement enabling radius is a reinforcement point.
    if (still && type->reinforcement_point)
        return flags.contains(allied ? "FRIENDLY_REINFORCEMENT_POINT" : "ENEMY_REINFORCEMENT_POINT");
    const bool structure = still;
    const std::string flag = std::string(allied ? "FRIENDLY_" : "ENEMY_") + (structure ? "STRUCTURE" : "UNIT");
    return flags.contains(flag);
}

inline std::vector<Target> TacticalWorld::targets(const Engine& engine, const PlayerAi& player) const {
    static_cast<void>(player);
    std::vector<Target> result;
    for (const ViewUnit& unit : host_.view->units) {
        if (!object_target(unit)) continue;
        Target target;
        target.object = unit.id;
        target.name = "OBJECT_" + std::to_string(unit.id);
        result.push_back(std::move(target));
    }
    // WLAI-05: a land battle's regions are the map's hint zones in map order, not squares of the space grid; a map
    // without zones has no region target.
    if (host_.setup.domain == tactical::BattleDomain::land) {
        const auto* zones = land_zones(host_);
        for (std::size_t index = 0; zones != nullptr && index < zones->zones.size(); ++index) {
            const AiZone& zone = zones->zones[index];
            Target target;
            target.cell_x = static_cast<std::int32_t>(index);
            target.x = zone.x;
            target.y = zone.y;
            target.region = zone_rect(*zones, zone);
            target.name = zone.name;
            result.push_back(std::move(target));
        }
        return result;
    }
    if (!host_.setup.bounds) return result;
    const AiBounds& bounds = host_.setup.cell_bounds ? *host_.setup.cell_bounds : *host_.setup.bounds;
    const Real size = engine.data().constants.region_size;
    const std::int64_t columns = ceiling(to_single((bounds.right - bounds.left) / size));
    const std::int64_t rows = ceiling(to_single((bounds.top - bounds.bottom) / size));
    for (std::int64_t column = 0; column < columns; ++column) {
        for (std::int64_t row = 0; row < rows; ++row) {
            const std::string name = "CELL_" + std::to_string(column) + "_" + std::to_string(row);
            Target target;
            target.cell_x = static_cast<std::int32_t>(column);
            target.cell_y = static_cast<std::int32_t>(row);
            target.region.x = to_single(bounds.left + real(column) * size);
            target.region.y = to_single(bounds.bottom + real(row) * size);
            target.region.width = clamp_to(size, Real{}, to_single(bounds.right - target.region.x));
            target.region.height = clamp_to(size, Real{}, to_single(bounds.top - target.region.y));
            target.x = to_single(target.region.x + size / real(2));
            target.y = to_single(target.region.y + size / real(2));
            target.name = name;
            result.push_back(std::move(target));
        }
    }
    return result;
}

} // namespace eawr::script::foc::ai
