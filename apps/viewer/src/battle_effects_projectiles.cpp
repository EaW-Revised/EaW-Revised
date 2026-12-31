#include "eawr/core/load_profile.hpp"
#include "battle_effects.hpp"
#include "eawr/presentation/particles/lane_guard.hpp"
#include "frame_timer.hpp"
#include "laser_line.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/presentation/live/laser_quads.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <utility>

#include "battle_effects_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_effects_detail;

namespace {
// #862: how long an ability shot's projectile ID is remembered after its launch tick (its flight
// and hit fall well inside: a shot's Max_Travel_Distance over its speed is far shorter).
constexpr std::uint64_t ability_projectile_memory = 900;
[[nodiscard]] float dot(const V a, const V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] V cross(const V a, const V b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
[[nodiscard]] float length(const V a) { return std::sqrt(dot(a, a)); }
[[nodiscard]] std::optional<V> normalized(const V a) {
    const float size = length(a);
    if (!(size > 1.0e-6F) || !std::isfinite(size)) return std::nullopt;
    return scale(a, 1.0F / size);
}

// The view in the source basis: eye, unit forward, unit up, clip planes.
struct View final {
    V eye{};
    V forward{0.0F, 1.0F, 0.0F};
    V up{0.0F, 0.0F, 1.0F};
    float near_plane{1.0F};
    float far_plane{20000.0F};
};

[[nodiscard]] View view_of(const FixedCamera& camera) {
    View view;
    view.eye = vec(space::source_from_render(camera.eye));
    const V target = vec(space::source_from_render(camera.target));
    if (const auto forward = normalized(sub(target, view.eye))) view.forward = *forward;
    if (const auto up = normalized(vec(space::source_from_render(camera.up)))) view.up = *up;
    view.near_plane = camera.near_plane;
    view.far_plane = std::max(camera.far_plane, camera.near_plane + 1.0F);
    return view;
}

// BP-04/BP-07: normalised linear view depth, not the projected depth-buffer value.
[[nodiscard]] float normalized_view_z(const View& view, const V point) {
    return (dot(sub(point, view.eye), view.forward) - view.near_plane) / (view.far_plane - view.near_plane);
}

// The screen-aligned unit along `direction` (its part across the view) and the view-plane unit
// perpendicular to it; the across-view length of `direction` (a unit vector) comes back too.
struct ScreenAxes final {
    V along{};
    V side{};
    float across{};
};
[[nodiscard]] ScreenAxes screen_axes(const View& view, const V centre, const V direction) {
    const V across = sub(direction, scale(view.forward, dot(direction, view.forward)));
    ScreenAxes axes;
    axes.across = length(across);
    axes.along = normalized(across).value_or(view.up);
    if (const auto tangent = live::projectile_screen_axis(
            {view.eye.x, view.eye.y, view.eye.z}, {view.forward.x, view.forward.y, view.forward.z},
            {centre.x, centre.y, centre.z}, {direction.x, direction.y, direction.z})) {
        axes.along = vec(*tangent);
    }
    axes.side = normalized(cross(view.forward, axes.along)).value_or(cross(view.forward, view.up));
    return axes;
}

// This file's only vertex writer: the streams keep exact bounds (#8471).
void push(particles::VertexStream& stream, const V position, const particles::Color colour, const float u, const float v) {
    live::push_vertex(stream, position, colour, u, v);
}

// A projectile's pose as a live ship's (BP-60): Q24 position and R-ROT-01 yaw and pitch.
[[nodiscard]] std::optional<SpacePopulation::LivePose> live_pose(const std::size_t ship, const live::ProjectilePose& pose) {
    SpacePopulation::LivePose placed;
    placed.ship = ship;
    const std::array<double, 5> source{pose.position[0], pose.position[1], pose.position[2], pose.yaw_degrees,
                                       pose.pitch_degrees};
    std::array<sim::math::Fixed, 5> values{};
    for (std::size_t index = 0; index < values.size(); ++index) {
        auto fixed = scene::fixed_from_binary32(static_cast<float>(source[index]));
        if (!fixed) return std::nullopt;
        values[index] = fixed.value();
    }
    placed.position = {values[0], values[1], values[2]};
    placed.yaw_degrees = values[3];
    placed.pitch_degrees = values[4];
    return placed;
}
// A projectile slot's live entity depends only on its pool and slot index, never on when the slot was created:
// the emitters' seeds use it, so the growth schedule must not move them. Slot 0 keeps the id it always had.
[[nodiscard]] sim::EntityId projectile_slot_entity(const std::size_t pool_ordinal, const std::size_t slot) noexcept {
    constexpr sim::EntityId first_slot_entity = std::numeric_limits<sim::EntityId>::max() / 8U;
    if (slot == 0) return first_slot_entity + pool_ordinal;
    return first_slot_entity + ((static_cast<sim::EntityId>(pool_ordinal) + 1U) << 20U) + slot;
}
} // namespace

void BattleEffects::plan_projectile_models(std::vector<SpacePopulation::Options::PlacedShip>& placed_ships) {
    // Between the launch slots (max / 4 up) and the session's own entities.
    for (auto& [type, looks] : types_) {
        // #862: an ability shot (AB-66) may fly a model of its own.
        std::vector<ProjectileLook*> all;
        for (auto& [slot, look] : looks.weapons) all.push_back(&look);
        for (auto& [slot, look] : looks.ability_weapons) all.push_back(&look);
        for (auto& [holder, weapons] : looks.lucky_weapons)
            for (auto& [slot, look] : weapons) all.push_back(&look);
        for (auto& [slot, look] : looks.barrage_weapons) all.push_back(&look);
        for (auto& [slot, look] : looks.maximum_firepower_weapons) all.push_back(&look);
        for (auto& [slot, look] : looks.charged_weapons) all.push_back(&look);
        for (ProjectileLook* const entry : all) {
            ProjectileLook& look = *entry;
            if (look.render != Render::model) continue;
            const auto [known, added] = model_pools_.try_emplace(look.projectile);
            ModelPool& pool = known->second;
            look.pool = &pool;
            if (!added) continue;
            pool.ordinal = model_pools_.size() - 1U;
            for (std::size_t index = 0; index < pool.slots.size(); ++index) {
                SpacePopulation::Options::PlacedShip ship;
                ship.object_id = look.projectile;
                ship.live_entity = projectile_slot_entity(pool.ordinal, index);
                ship.projectile_slot = true;
                model_ship_slot_.emplace(placed_ships.size(), ModelSlot{&pool, index});
                pool.ships.push_back(placed_ships.size());
                placed_ships.push_back(std::move(ship));
            }
        }
    }
}

void BattleEffects::note_types(const tactical::TacticalSnapshot& previous, const tactical::TacticalSnapshot& latest) {
    const auto pair = SnapshotPair::of(previous, latest);
    if (noted_pair_ == pair) return;
    noted_pair_ = pair;
    spawned_projectile_types_.clear();
    for (const auto& spawn : previous.ability_spawns()) spawned_projectile_types_[spawn.id] = spawn.type;
    for (const auto& spawn : latest.ability_spawns()) spawned_projectile_types_[spawn.id] = spawn.type;
    const auto prev_key = std::pair<const void*, std::uint64_t>{&previous, previous.completed_tick()};
    const auto latest_key = std::pair<const void*, std::uint64_t>{&latest, latest.completed_tick()};
    if (!noted_latest_ || *noted_latest_ != prev_key) {
        for (const tactical::TacticalInstance& instance : previous.instances()) entity_types_[instance.entity_id] = instance.type_id;
    }
    if (!noted_latest_ || *noted_latest_ != latest_key) {
        for (const tactical::TacticalInstance& instance : latest.instances()) entity_types_[instance.entity_id] = instance.type_id;
        noted_latest_ = latest_key;
    }
}

const BattleEffects::ProjectileLook* BattleEffects::look_of(const tactical::Projectile& projectile) const {
    if (projectile.profile_key) {
        const auto& key = *projectile.profile_key;
        const auto type = types_.find(key.type);
        if (type == types_.end()) return nullptr;
        if (key.kind == tactical::ProjectileProfileKind::lucky_shot) {
            const auto holder = type->second.lucky_weapons.find(key.holder);
            if (holder == type->second.lucky_weapons.end()) return nullptr;
            const auto look = holder->second.find(key.weapon);
            return look == holder->second.end() ? nullptr : &look->second;
        }
        const auto& looks = key.kind == tactical::ProjectileProfileKind::ability ? type->second.ability_weapons
            : key.kind == tactical::ProjectileProfileKind::barrage ? type->second.barrage_weapons
            : key.kind == tactical::ProjectileProfileKind::maximum_firepower ? type->second.maximum_firepower_weapons
            : key.kind == tactical::ProjectileProfileKind::charged_blast && type->second.charged_weapons.contains(key.weapon)
                ? type->second.charged_weapons : type->second.weapons;
        const auto look = looks.find(key.weapon);
        return look == looks.end() ? nullptr : &look->second;
    }
    if (const auto spawn = spawned_projectile_types_.find(projectile.id); spawn != spawned_projectile_types_.end()) {
        const auto type = types_.find(spawn->second);
        if (type == types_.end()) return nullptr;
        const auto look = type->second.weapons.find(tactical::object_weapon);
        return look == type->second.weapons.end() ? nullptr : &look->second;
    }
    std::optional<tactical::TypeId> shooter_type;
    if (const auto known = projectile_shooters_.find(projectile.id); known != projectile_shooters_.end()) {
        shooter_type = known->second;
    } else if (const auto type = entity_types_.find(projectile.shooter); type != entity_types_.end()) {
        shooter_type = type->second;
    }
    if (!shooter_type) return nullptr;
    const auto type = types_.find(*shooter_type);
    if (type == types_.end()) return nullptr;
    if (ability_projectiles_.contains(projectile.id)) {
        const auto ability = type->second.ability_weapons.find(projectile.weapon);
        if (ability != type->second.ability_weapons.end()) return &ability->second;
    }
    if (barrage_projectiles_.contains(projectile.id)) {
        const auto barrage = type->second.barrage_weapons.find(projectile.weapon);
        if (barrage != type->second.barrage_weapons.end()) return &barrage->second;
    }
    const auto weapon = type->second.weapons.find(projectile.weapon);
    return weapon == type->second.weapons.end() ? nullptr : &weapon->second;
}

const BattleEffects::ProjectileLook* BattleEffects::flight_look(const tactical::Projectile& projectile,
                                                                 const ProjectileVisibility& state) const {
    // A launch profile resolves solely through the prepared type tables. The
    // unkeyed path depends on current shooter and ability metadata, so repeat it.
    if (projectile.profile_key && state.look && state.look_profile == projectile.profile_key) return state.look;
    return look_of(projectile);
}

void BattleEffects::observe_projectiles(const tactical::TacticalSnapshot& previous,
                                        const tactical::TacticalSnapshot& latest, const double presented_tick,
                                        ProjectileObserver observer) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    if (!model_emitter_samples_.empty()) model_emitter_samples_.clear();
    projectile_observer_ = std::move(observer);
    // A later frame of the same tick reads the same rows: a shot whose look its launch profile fixed learns nothing
    // new from them, only its fade moves on.
    const auto pair = SnapshotPair::of(previous, latest);
    const bool repeated = observed_pair_ == pair;
    observed_pair_ = pair;
    if (!repeated) noted_pair_.reset();
    // WLAB-56, WLAN-27: the ability rows follow the same whole tick as land playback.
    // At the end of the interval (including a paused final frame) that is latest.
    const auto& presented = presented_flights_.select(previous, latest, presented_tick);
    const auto observe = [&](const tactical::Projectile& projectile, ProjectileVisibility& state, const bool historical) {
        const auto& snapshot = historical ? previous : presented_flights_.ability(projectile.id) ? presented : latest;
        const double tick = historical ? static_cast<double>(previous.completed_tick()) : presented_tick;
        // A keyed projectile whose launch profile already resolved its look depends only on profile_key
        // and keeps its fixed owner; avoid re-querying snapshot instances and spawns every tick.
        const bool keyed_resolved = projectile.profile_key && state.look != nullptr
            && state.look_profile == projectile.profile_key;
        if (!keyed_resolved && (!repeated || historical || !projectile.profile_key || state.look == nullptr
            || state.look_profile != projectile.profile_key)) {
            // Historical observations need only this shot's metadata. Reuse the
            // snapshot's ordered indices, without traversing every unit per tick.
            if (const auto* shooter = space::find_instance(snapshot, projectile.shooter))
                entity_types_[projectile.shooter] = shooter->type_id;
            const auto spawns = snapshot.ability_spawns();
            if (!spawns.empty()) {
                const auto spawn = std::lower_bound(spawns.begin(), spawns.end(), projectile.id,
                    [](const auto& item, const std::uint64_t id) { return item.id < id; });
                if (spawn != spawns.end() && spawn->id == projectile.id)
                    spawned_projectile_types_[projectile.id] = spawn->type;
            }
            state.owner = projectile.owner;
            if (const auto* look = flight_look(projectile, state)) {
                state.look = look;
                state.look_profile = projectile.profile_key;
            }
        }
        const auto fog_tick = snapshot.completed_tick();
        const bool limbo = projectile.muzzle_delay_until != 0 && fog_tick <= projectile.muzzle_delay_until;
        state.hide.advance(tick, limbo, state.look && state.look->immediate_fog, [&] {
            if (state.look && !state.look->visible_to_enemy)
                return projectile_observer_ && projectile_observer_(projectile.owner, projectile.position, fog_tick, false);
            return !state.look || !state.look->hide_when_fogged
                || (projectile_observer_ && projectile_observer_(projectile.owner, projectile.position, fog_tick, true));
        });
    };
    live::observe_flying_projectiles(projectile_visibility_, previous.render_projectiles(), presented_flights_.rows(), observe);
}

bool BattleEffects::projectile_terminal_admitted(const tactical::CombatEvent& event) const {
    const auto state = projectile_visibility_.find(event.target);
    if (state == projectile_visibility_.end()) return false;
    // WPJ-40: decoration creation requires both model admission and the
    // projectile object's current local fog query, independent of endpoints.
    return state->second.hide.drawn() && projectile_observer_
        && projectile_observer_(state->second.owner, event.aim, event.tick,
            !state->second.look || state->second.look->visible_to_enemy);
}

float BattleEffects::projectile_model_opacity(const std::size_t ship) const {
    if (const auto* posed = model_emitter_samples_.find(ship)) return posed->second.opacity;
    const auto slot = model_ship_slot_.find(ship);
    if (slot == model_ship_slot_.end()) return 1.0F;
    const auto id = slot->second.pool->slots.bound(slot->second.index);
    if (!id) return 0.0F;
    const auto state = projectile_visibility_.find(*id);
    return state != projectile_visibility_.end() ? state->second.hide.opacity() : 0.0F;
}

std::optional<std::pair<double, std::uint64_t>> BattleEffects::projectile_model_birth(const std::size_t ship,
    const tactical::TacticalSnapshot& latest, const SnapshotAt& snapshot_at) {
    // A first sighting still needs the original snapshot walk. The sample
    // remains read-only even if the owner discovers the birth in this frame.
    if (const auto* posed = model_emitter_samples_.find(ship); posed && posed->second.birth)
        return std::pair{*posed->second.birth, posed->second.projectile};
    const auto slot = model_ship_slot_.find(ship);
    if (slot == model_ship_slot_.end()) return std::nullopt;
    const auto id = slot->second.pool->slots.bound(slot->second.index);
    if (!id) return std::nullopt;
    if (const auto cached = model_births_.find(*id); cached != model_births_.end())
        return std::pair{cached->second, *id};
    const auto visible_in = [id](const tactical::TacticalSnapshot& snapshot) {
        const auto rows = snapshot.render_projectiles();
        const auto found = std::lower_bound(rows.begin(), rows.end(), *id,
            [](const auto& row, const auto wanted) { return row.id < wanted; });
        return found != rows.end() && found->id == *id
            && (found->muzzle_delay_until == 0 || snapshot.completed_tick() > found->muzzle_delay_until);
    };
    // Combat models preview their birth in the preceding interval. A weapon leaving
    // the hand first exists at the release tick and may still be bound before catch.
    const bool ability = presented_flights_.ability(*id);
    if (!ability && !visible_in(latest)) return std::nullopt;
    auto first = ability ? presented_flights_.tick() : latest.completed_tick();
    while (first > 0 && snapshot_at) {
        const auto earlier = snapshot_at(first - 1U);
        if (!earlier || !visible_in(*earlier)) break;
        --first;
    }
    const double birth = static_cast<double>(!ability && first > 0 ? first - 1U : first);
    model_births_.emplace(*id, birth);
    return std::pair{birth, *id};
}

void BattleEffects::pose_projectile_models(const tactical::TacticalSnapshot& previous,
                                           const tactical::TacticalSnapshot& latest, const double alpha,
                                           const UnitLookup&, std::vector<SpacePopulation::LivePose>& live,
                                           BattleScene* population, GodotRenderer* renderer) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    modelled_now_.clear();
    posed_ships_.clear();
    if (!model_emitter_samples_.empty()) model_emitter_samples_.clear();
    late_shots_.clear();
    late_alpha_ = alpha;
    if (released_ || model_pools_.empty()) return;
    // Birth metadata follows the projectile identity, not its reusable renderer slot.
    // Retire it with the snapshot so the cache stays bounded by live demand.
    live::retain_flying_projectiles(model_births_, presented_flights_.rows());
    note_types(previous, latest);
    // WPJ-38/39: join the sorted snapshot and visibility rows before grouping by model.
    // The snapshots and visibility map stay intact through binding and posing.
    // Pool growth only appends proxies. Visibility retirement happens later.
    for (auto& [name, pool] : model_pools_) pool.flights.clear();
    auto birth = model_births_.cbegin();
    const auto earlier = previous.render_projectiles();
    auto prior = earlier.begin();
    auto visible = projectile_visibility_.begin();
    for (const tactical::Projectile& projectile : presented_flights_.rows()) {
        if (projectile.muzzle_delay_until != 0 && latest.completed_tick() <= projectile.muzzle_delay_until) continue;
        while (visible != projectile_visibility_.end() && visible->first < projectile.id) ++visible;
        if (visible == projectile_visibility_.end() || visible->first != projectile.id || !visible->second.hide.drawn()) continue;
        const ProjectileLook* look = flight_look(projectile, visible->second);
        if (look == nullptr || look->render != Render::model || look->pool == nullptr) continue;
        while (prior != earlier.end() && prior->id < projectile.id) ++prior;
        // The birth table, like the two snapshots, is in flight ID order.
        while (birth != model_births_.cend() && birth->first < projectile.id) ++birth;
        const auto known = birth != model_births_.cend() && birth->first == projectile.id
            ? std::optional<double>{birth->second} : std::nullopt;
        static_cast<ModelPool*>(look->pool)->flights.push_back({&projectile,
            prior != earlier.end() && prior->id == projectile.id ? &*prior : nullptr, &visible->second, known});
    }
    auto& ids = model_flight_ids_;
    for (auto& [name, pool] : model_pools_) {
        ids.clear();
        ids.reserve(pool.flights.size());
        for (const auto& flight : pool.flights) ids.push_back(flight.current->id);
        pool.peak_requested = std::max(pool.peak_requested, ids.size());
        bool grow_called = false;
        const auto attempts_before = pool.slots.growth_attempts();
        const auto grow = [&](const live::ProjectileModelSlots::GrowthRequest request) {
            using Slots = live::ProjectileModelSlots;
            grow_called = true;
            pool.last_refusal = {};
            pool.last_refusal_bytes = 0;
            pool.budget_probe_available = renderer->proxy_budget().probe_available;
            const auto old_size = pool.ships.size();
            pool.ships.reserve(request.preferred);
            std::vector<SpacePopulation::Options::PlacedShip> placed;
            placed.reserve(request.preferred - old_size);
            // Stage map nodes before backend publication: adding an index must
            // never fail after a proxy has been successfully admitted.
            decltype(model_ship_slot_) staged;
            for (std::size_t index = old_size; index < request.preferred; ++index) {
                SpacePopulation::Options::PlacedShip ship;
                ship.object_id = name;
                ship.live_entity = projectile_slot_entity(pool.ordinal, index);
                ship.projectile_slot = true;
                placed.push_back(std::move(ship));
                staged.emplace(index - old_size, ModelSlot{&pool, index});
            }
            auto result = population->append_model_proxies(*renderer, pool.ships.front(), placed);
            // Spare chunk capacity is optional under pressure; live demand is not.
            if (result.outcome == ProxyOutcome::refused_budget && request.minimum < request.preferred) {
                placed.resize(request.minimum - old_size);
                result = population->append_model_proxies(*renderer, pool.ships.front(), placed);
            }
            if (result.outcome != ProxyOutcome::reserved) {
                pool.last_refusal = result.reason;
                return Slots::GrowthResult{result.outcome == ProxyOutcome::refused_budget
                    ? Slots::GrowthStatus::refused_budget : result.outcome == ProxyOutcome::invalid_recipe
                    ? Slots::GrowthStatus::invalid_recipe : Slots::GrowthStatus::allocation_failed,
                    old_size, result.bytes};
            }
            for (std::size_t offset = 0; offset < placed.size(); ++offset) {
                const auto ship = result.first_slot + offset;
                pool.ships.push_back(ship);
                auto node = staged.extract(offset);
                node.key() = ship;
                model_ship_slot_.insert(std::move(node));
            }
            pool.reserved_bytes += result.bytes;
            return Slots::GrowthResult{Slots::GrowthStatus::admitted, pool.ships.size(), result.bytes};
        };
        // reference_wrapper keeps the callback non-owning: no closure heap
        // allocation on steady frames that never ask the backend to grow.
        const live::ProjectileModelSlots::Reserve reserve = population && renderer
            ? live::ProjectileModelSlots::Reserve(std::cref(grow)) : live::ProjectileModelSlots::Reserve{};
        const auto slots = pool.slots.bind(ids, reserve);
        if (pool.slots.last_growth().status != live::ProjectileModelSlots::GrowthStatus::admitted) {
            pool.last_refusal_bytes = pool.slots.last_growth().bytes;
            if (!reserve) pool.last_refusal = "proxy_recipe_unavailable";
            else if (pool.last_refusal.empty() || (!grow_called && pool.slots.growth_attempts() != attempts_before))
                pool.last_refusal = "proxy_owner_allocation";
        }
        for (std::size_t index = 0; index < slots.size(); ++index) {
            if (slots[index]) continue;
            auto& visibility = *pool.flights[index].visibility;
            if (!visibility.model_denied) {
                visibility.model_denied = true;
                ++pool.unique_denied_flights;
            }
            if (pool.slots.last_growth().status == live::ProjectileModelSlots::GrowthStatus::refused_budget)
                ++pool.budget_refusals;
            else if (pool.slots.last_growth().status == live::ProjectileModelSlots::GrowthStatus::invalid_recipe)
                ++pool.recipe_refusals;
            else ++pool.allocation_failures;
        }
        // The model is composed by the time a shot asks for it.
        if (late_population_ != nullptr && !pool.plain_read && !ids.empty() && !pool.ships.empty()) {
            pool.plain = late_population_->plain_surfaces(pool.ships.front());
            pool.plain_read = true;
        }
        const bool late = late_population_ != nullptr && pool.plain.has_value();
        if (late) pool.late.resize(pool.ships.size());
        pool.opacities.resize(pool.ships.size());
        const auto spawns = latest.ability_spawns();
        // A drawn shot's opacity and report entry, whoever places its model.
        const auto show = [&](const ModelFlight& flight, const std::size_t slot) {
            const tactical::Projectile& projectile = *flight.current;
            auto& visibility = *flight.visibility;
            const float opacity = visibility.hide.opacity();
            if (pool.opacities[slot] != opacity) {
                pool.opacities[slot] = opacity;
                posed_ships_.push_back({pool.ships[slot], opacity});
            }
            modelled_now_.push_back(projectile.id);
            if (ability_projectiles_.contains(projectile.id) || barrage_projectiles_.contains(projectile.id)) ++ability_shots_drawn_[name];
            if (projectile.reflected) ++reflected_shots_drawn_[name];
            // A failed pose must never create a report entry. Historical
            // samples and subsequent poses update this same stable node.
            auto*& last = visibility.last_model_tick;
            if (!last) last = &model_last_posed_tick_[projectile.id];
            const auto tick = presented_flights_.ability(projectile.id) ? presented_flights_.tick() : latest.completed_tick();
            *last = std::max(*last, tick);
        };
        for (std::size_t index = 0; index < ids.size(); ++index) {
            if (!slots[index]) continue;
            const auto& flight = pool.flights[index];
            const tactical::Projectile& projectile = *flight.current;
            // An ability's object stands where its spawn says, so it is posed whole.
            const bool later = late
                && (spawns.empty() || !std::ranges::binary_search(spawns, projectile.id, {}, &tactical::AbilitySpawnState::id));
            if (later && pool.plain->bare) {
                if (!live::projectile_faces(projectile)) continue;
                late_shots_.push_back({&projectile, flight.before, &pool, *slots[index]});
                show(flight, *slots[index]);
                continue;
            }
            auto pose = live::interpolate_projectile(flight.before, projectile, alpha);
            const auto entry = std::lower_bound(spawns.begin(), spawns.end(), projectile.id,
                [](const auto& spawn, const std::uint64_t id) { return spawn.id < id; });
            if (entry != spawns.end() && entry->id == projectile.id && entry->kind != tactical::AbilityKind::cluster_bomb) {
                const auto& spawn = *entry;
                pose = live::ProjectilePose{{to_float(spawn.position.x), to_float(spawn.position.y), to_float(spawn.position.z)}, 0, 0};
                if (auto frame = sim::math::to_matrix(spawn.rotation, spawn.position)) {
                    pose->yaw_degrees = live::instance_yaw_degrees(frame.value());
                    pose->pitch_degrees = live::instance_pitch_degrees(frame.value());
                }
            }
            if (!pose) continue;
            if (auto placed = live_pose(pool.ships[*slots[index]], *pose)) {
                placed->pieces_later = later;
                live.push_back(std::move(*placed));
                if (later) late_shots_.push_back({&projectile, flight.before, &pool, *slots[index]});
                const auto ship = pool.ships[*slots[index]];
                model_emitter_samples_[ship] = {projectile.id, flight.visibility->hide.opacity(), flight.birth};
                show(flight, *slots[index]);
            }
        }
    }
    std::sort(modelled_now_.begin(), modelled_now_.end());
}

void BattleEffects::place_late_shots(const GodotRenderer& renderer, std::vector<sim::RenderInstance>& instances) {
    if (late_shots_.empty() || late_population_ == nullptr) return;
    instances.reserve(instances.size() + late_shots_.size());
    const ModelPool* pool = nullptr;
    float reach = 0.0F;
    bool all = false;
    for (const LateShot& shot : late_shots_) {
        if (shot.pool != pool) {
            pool = shot.pool;
            reach = pool->plain->reach;
            all = late_population_->listing_loads(renderer, pool->ships.front());
        }
        const auto position = live::interpolate_projectile_position(shot.before, *shot.current, late_alpha_);
        const std::array<float, 3> centre{static_cast<float>(position[0]), static_cast<float>(position[2]),
                                          static_cast<float>(-position[1])};
        // Twice the reach: a part that turns towards the camera can swing out of the box measured at rest.
        if (!all && !renderer.in_view(centre, 2.0F * reach)) {
            ++late_out_of_view_;
            continue;
        }
        const std::size_t ship = pool->ships[shot.slot];
        LatePlace& place = shot.pool->late[shot.slot];
        const bool straight = live::projectile_holds_course(shot.before, *shot.current);
        if (straight && place.placed && place.straight && place.course == shot.current->step) {
            const auto x = scene::fixed_from_binary32(static_cast<float>(position[0]));
            const auto y = scene::fixed_from_binary32(static_cast<float>(position[1]));
            const auto z = scene::fixed_from_binary32(static_cast<float>(position[2]));
            place.placed = x && y && z && late_population_->move_plain_model(ship, {x.value(), y.value(), z.value()}, place.model);
        } else {
            const auto pose = live::interpolate_projectile(shot.before, *shot.current, late_alpha_);
            const auto placed = pose ? live_pose(ship, *pose) : std::nullopt;
            place.placed = placed && late_population_->place_plain_model(*placed, place.model);
            place.straight = straight;
            place.course = shot.current->step;
        }
        if (!place.placed) continue;
        ++late_placed_;
        instances.insert(instances.end(), place.model.pieces.begin(), place.model.pieces.end());
    }
}

std::optional<V> BattleEffects::ProjectileVisibility::launch_offset(const tactical::Projectile& launch,
    const std::uint64_t tick, const double weight) const {
    if (!land_launch || launch_tick != tick) return std::nullopt;
    return scale(sub(*land_launch, vec(launch.position)), static_cast<float>(weight));
}

std::optional<ProjectileSample> BattleEffects::projectile_model_pose_at(
    const SpacePopulation& population, const std::size_t ship, const SnapshotAt& snapshot_at, const double tick) const {
    const auto found = model_ship_slot_.find(ship);
    if (found == model_ship_slot_.end() || !snapshot_at) return std::nullopt;
    // #491: every tick this answers is a catch-up sample, always older than this frame's own, so
    // it must see the binding pose_projectile_models's bind() call started from this frame, not
    // the one it just computed for the frame's own (later) presented tick.
    const auto projectile = found->second.pool->slots.bound_before(found->second.index);
    if (!projectile) return std::nullopt;
    const auto visibility = projectile_visibility_.find(*projectile);
    if (visibility == projectile_visibility_.end() || !visibility->second.hide.drawn()) return std::nullopt;
    const auto base = static_cast<std::uint64_t>(std::max(0.0, std::floor(tick + 1.0e-9)));
    const auto before = snapshot_at(base);
    const auto after = snapshot_at(base + 1U);
    if (!after) return std::nullopt;
    const auto find = [id = *projectile](const tactical::TacticalSnapshot& snapshot) -> const tactical::Projectile* {
        const auto list = snapshot.render_projectiles();
        const auto item = std::lower_bound(list.begin(), list.end(), id,
            [](const tactical::Projectile& entry, const std::uint64_t key) { return entry.id < key; });
        return item != list.end() && item->id == id ? &*item : nullptr;
    };
    const auto* prior = before ? find(*before) : nullptr;
    const auto* latest = find(*after);
    // Catch-up samples use the same membership as the model pass. The appended
    // ability rows have no terminal combat event to sample after the catch.
    const auto appended = [](const tactical::TacticalSnapshot& snapshot, const tactical::Projectile* shot) {
        return shot && shot >= snapshot.render_projectiles().data() + snapshot.projectiles().size();
    };
    const bool ability = (before && appended(*before, prior)) || appended(*after, latest);
    if (ability && !prior) return std::nullopt;
    if (ability && !latest) latest = prior;
    if (latest == nullptr || (latest->muzzle_delay_until != 0 && after->completed_tick() <= latest->muzzle_delay_until)) return std::nullopt;
    const double alpha = std::clamp(tick - static_cast<double>(base), 0.0, 1.0);
    auto pose = live::interpolate_projectile(prior, *latest, alpha);
    const auto spawns = after->ability_spawns();
    const auto entry = std::lower_bound(spawns.begin(), spawns.end(), latest->id,
        [](const auto& spawn, const std::uint64_t id) { return spawn.id < id; });
    if (entry != spawns.end() && entry->id == latest->id && entry->kind != tactical::AbilityKind::cluster_bomb) {
        const auto& spawn = *entry;
        pose = live::ProjectilePose{{to_float(spawn.position.x), to_float(spawn.position.y), to_float(spawn.position.z)}, 0, 0};
        if (auto frame = sim::math::to_matrix(spawn.rotation, spawn.position)) {
            pose->yaw_degrees = live::instance_yaw_degrees(frame.value());
            pose->pitch_degrees = live::instance_pitch_degrees(frame.value());
        }
    }
    if (!pose) return std::nullopt;
    // Catch-up trail samples use the same first segment as the presented model.
    if (!ability) {
        if (const auto offset = visibility->second.launch_offset(prior ? *prior : *latest,
                (prior ? before : after)->completed_tick(), prior ? 1 - alpha : 1)) {
            pose->position[0] += offset->x;
            pose->position[1] += offset->y;
            pose->position[2] += offset->z;
        }
    }
    const auto placed = live_pose(ship, *pose);
    if (!placed) return std::nullopt;
    return ProjectileSample{{*projectile, ability ? base : after->completed_tick()}, population.live_transform(*placed)};
}

void BattleEffects::record_projectile_pose(const ProjectileSample::Stamp posed) {
    auto& last = model_last_posed_tick_[posed.projectile];
    last = std::max(last, posed.tick);
}

BattleEffects::Batch* BattleEffects::batch(const Render render) {
    Batch& target = render == Render::kite ? kites_ : beams_;
    if (target.resource == 0) {
        // BP-05, BP-09: additive, depth tested, no depth write, no culling (PrimAdditive's state).
        particles::EmitterRenderPlan plan;
        plan.family = render == Render::kite ? particles::RenderFamily::kites : particles::RenderFamily::billboard;
        plan.blend_selector = 1;
        plan.program = "Engine/PrimAdditive.fx";
        plan.technique = "t1";
        plan.blend = particles::Blend::additive;
        plan.phase = particles::DrawPhase::transparent;
        plan.depth_test = true;
        plan.depth_write = false;
        plan.texture = render == Render::kite ? "p_particle_master.tga" : "W_Laser_Pill.tga";
        plan.nearest_mip_sampling = render == Render::beam;
        plan.drawable = true;
        target.resource = backend_->create_emitter(plan);
        if (target.resource == 0) {
            failure_ = "laser batch " + plan.texture + ": " + backend_->failure_cause();
            return nullptr;
        }
    }
    return &target;
}

std::optional<V> BattleEffects::posed_land_launch(const tactical::Projectile& projectile, const tactical::TypeId shooter_type,
    const tactical::TacticalSnapshot& birth, const tactical::TacticalSnapshot& prefire) const {
    const auto type = types_.find(shooter_type);
    if (type == types_.end()) return std::nullopt;
    for (const auto& shot : birth.combat_events()) {
        if (shot.kind != tactical::CombatEventKind::weapon_fired || shot.shooter != projectile.shooter
            || shot.weapon != projectile.weapon || shot.origin != projectile.position) continue;
        if (shot.weapon != tactical::object_weapon) {
            if (shot.weapon >= type->second.land_fire_bones.size()) return std::nullopt;
            const auto& pair = type->second.land_fire_bones[shot.weapon];
            const auto place = [&](std::size_t index) -> std::optional<V> {
                if (!pair[index]) return std::nullopt;
                return land_muzzle_lookup_(shot.shooter, *pair[index], prefire);
            };
            const auto a = place(shot.presentation_b ? 1 : 0);
            if (!a || !shot.presentation_box || pair[0] == pair[1]) return a;
            const auto b = place(1);
            if (!b) return std::nullopt;
            const auto sample = [&](float x, float y, std::size_t coord) {
                return std::min(x, y) + std::abs(y - x) * ((*shot.presentation_box)[coord] / 32767.0F);
            };
            return V{sample(a->x, b->x, 0), sample(a->y, b->y, 1), sample(a->z, b->z, 2)};
        }
        if (!shot.presentation_muzzle) continue;
        const auto& bones = type->second.land_muzzle_bones;
        const auto index = *shot.presentation_muzzle;
        if (index < bones.size() && bones[index]) return land_muzzle_lookup_(shot.shooter, *bones[index], prefire);
    }
    return std::nullopt;
}

// Model slots are assigned before the chassis, attack layer and turrets have been
// posed. Resolve births after that pass, while the slot still belongs to this flight.
// As with a kite, hold that origin for the first segment only.
void BattleEffects::place_land_launches(SpacePopulation& population, const tactical::TacticalSnapshot& previous,
    const tactical::TacticalSnapshot& latest, const double alpha, std::span<sim::RenderInstance> instances) {
    if (!land_muzzle_lookup_ || model_emitter_samples_.empty()) return;
    std::vector<SpacePopulation::ProjectileShift> shifts;
    const auto find = [](const tactical::TacticalSnapshot& frame, std::uint64_t id) -> const tactical::Projectile* {
        const auto flights = frame.projectiles();
        const auto at = std::lower_bound(flights.begin(), flights.end(), id,
            [](const auto& entry, auto key) { return entry.id < key; });
        return at != flights.end() && at->id == id ? &*at : nullptr;
    };
    for (const auto& [ship, slot] : model_ship_slot_) {
        const auto* sample = model_emitter_samples_.find(ship);
        if (!sample) continue;
        const auto id = sample->second.projectile;
        const auto* now = find(latest, id);
        const auto* before = find(previous, id);
        if (!now) continue;
        const auto& launch = before ? *before : *now;
        if (launch.travelled.raw() || launch.muzzle_delay_until) continue;
        const auto type = entity_types_.find(launch.shooter);
        const auto visible = projectile_visibility_.find(id);
        if (type == entity_types_.end() || visible == projectile_visibility_.end()) continue;
        auto& visual = visible->second;
        const auto& birth = before ? previous : latest;
        // WDP-09: the floor tick still holds the pre-recoil pose only until birth.
        // If that sample was skipped, the simulation already placed the projectile.
        if (!before && !visual.land_launch && alpha < 1.0 && previous.completed_tick() + 1 == latest.completed_tick()) {
            visual.land_launch = posed_land_launch(launch, type->second, birth, previous);
            visual.launch_tick = birth.completed_tick();
        }
        if (const auto offset = visual.launch_offset(launch, birth.completed_tick(), before ? 1 - alpha : 1))
            shifts.push_back({ship, {offset->x, offset->y, offset->z}});
    }
    if (!shifts.empty()) population.shift_live_projectiles(shifts, instances);
}

template <typename ViewFrame>
bool BattleEffects::draw_flying_projectiles(const sim::tactical::TacticalSnapshot& previous, const sim::tactical::TacticalSnapshot& latest, const double alpha, const ViewFrame& view) {
    kites_.stream.clear();
    beams_.stream.clear();
    const live::SettledFlights::Pass pass{previous.completed_tick(), latest.completed_tick(), presented_flights_.rows().data(),
        presented_flights_.rows().size(), ability_noted_through_};
    if (settled_flights_.holds(pass, modelled_now_)) {
        models_drawn_ += modelled_now_.size();
        projectiles_hidden_ += pass.count - modelled_now_.size();
        return true;
    }
    settled_flights_.clear();
    const auto earlier = previous.render_projectiles();
    std::size_t cursor = 0;
    bool only_models = true;  // every flight is posed as a model, or hidden and would be one
    // Flights and lookup ranges ascend by ID. Keep the existing shooter type even
    // after death or reflection. Stage new nodes until the whole draw succeeds.
    auto known = projectile_shooters_.cbegin();
    auto visibility = projectile_visibility_.begin();
    auto modelled = modelled_now_.cbegin();
    std::map<std::uint64_t, tactical::TypeId> new_shooters;
    for (const tactical::Projectile& projectile : presented_flights_.rows()) {
        while (known != projectile_shooters_.cend() && known->first < projectile.id) ++known;
        std::optional<tactical::TypeId> shooter_type;
        if (known != projectile_shooters_.cend() && known->first == projectile.id) {
            shooter_type = known->second;
        } else if (const auto type = entity_types_.find(projectile.shooter); type != entity_types_.end()) {
            shooter_type = type->second;
            new_shooters.emplace_hint(new_shooters.end(), projectile.id, *shooter_type);
        }
        if (projectile.muzzle_delay_until != 0 && latest.completed_tick() <= projectile.muzzle_delay_until) {
            ++projectiles_hidden_;
            continue;
        }
        // HIDE_WHEN_FOGGED, approximated: shown while the local player sees its shooter or target.
        while (visibility != projectile_visibility_.end() && visibility->first < projectile.id) ++visibility;
        const bool observed = visibility != projectile_visibility_.end() && visibility->first == projectile.id;
        const ProjectileLook* look = observed ? flight_look(projectile, visibility->second) : nullptr;
        only_models = only_models && look != nullptr && look->render == Render::model;
        if (!observed || !visibility->second.hide.drawn()) {
            ++projectiles_hidden_;
            continue;
        }
        // #456: a model projectile flies on its pool's placed ship (pose_projectile_models).
        while (modelled != modelled_now_.cend() && *modelled < projectile.id) ++modelled;
        if (look != nullptr && look->render == Render::model
            && modelled != modelled_now_.cend() && *modelled == projectile.id) {
            ++models_drawn_;
            continue;
        }
        only_models = false;
        if (look == nullptr || look->render == Render::none || look->render == Render::model) {
            ++not_drawn_[look == nullptr ? std::string("<unknown weapon>") : look->projectile];
            continue;
        }
        while (cursor < earlier.size() && earlier[cursor].id < projectile.id) ++cursor;
        const tactical::Projectile* before =
            cursor < earlier.size() && earlier[cursor].id == projectile.id ? &earlier[cursor] : nullptr;
        const V now = vec(projectile.position);
        auto& visual = visibility->second;
        // WDP-09: hold the selected marker from before the shot restarted recoil.
        if (land_muzzle_lookup_ && !before && !visual.land_launch && projectile.travelled.raw() == 0 && shooter_type
            && alpha < 1.0 && previous.completed_tick() + 1 == latest.completed_tick()) {
            visual.land_launch = posed_land_launch(projectile, *shooter_type, latest, previous);
            visual.launch_tick = latest.completed_tick();
        }
        // Q5: keep the posed origin for the birth frame, then interpolate onto the first simulated step.
        V centre = now;
        if (before) {
            const V start = visual.land_launch && previous.completed_tick() == visual.launch_tick
                ? *visual.land_launch : vec(before->position);
            centre = add(start, scale(sub(now, start), static_cast<float>(alpha)));
        } else if (visual.land_launch && latest.completed_tick() == visual.launch_tick) {
            centre = *visual.land_launch;
        }
        const auto direction = normalized(vec(projectile.step));
        if (!direction) continue;
        // BP-02: the object axis B1 -> B2 is model +Y, and the model nose is -Y, so B1 -> B2 runs
        // against the flight: B1 is the front end.
        const V backward = scale(*direction, -1.0F);
        const ScreenAxes axes = screen_axes(view, centre, backward);
        Batch* target = batch(look->render);
        if (target == nullptr) return false;
        particles::VertexStream& stream = target->stream;
        const auto base = static_cast<std::uint32_t>(stream.vertices.size());
        if (look->render == Render::kite) {
            // BP-02 to BP-04: a diamond about the projectile, its long point towards B2, i.e. trailing
            // the flight; the glow cell centres on the projectile, so the thick end leads.
            const float width = presentation_constants::laser_width(look->width, laser_scales_.kite, normalized_view_z(view, centre));
            max_kite_width_ = std::max(max_kite_width_, width);
            if (!first_kite_depth_) first_kite_depth_ = std::array<float, 4>{
                dot(sub(centre, view.eye), view.forward), normalized_view_z(view, centre),
                laser_scales_.kite * normalized_view_z(view, centre) + 1.0F, width};
            const float reach = std::max(1.0F, look->length * axes.across);
            const particles::Color colour{look->colour[0], look->colour[1], look->colour[2],
                look->colour[3] * visibility->second.hide.opacity()};
            const auto quad = live::kite_quad(centre, axes.along, axes.side, width, reach, look->slot);
            for (const auto& corner : quad) push(stream, corner.position, colour, corner.u, corner.v);
            const V tail = quad[live::kite_tail].position;
            const V head = quad[live::kite_head].position;
            if (collect_axis_diagnostics_) {
                // BP-68: measure the drawn endpoints against an independently projected flight step.
                // This report uses perspective point division, rather than the axis construction.
                const auto project = [&](const V point) -> std::optional<V> {
                    const V ray = sub(point, view.eye);
                    const float depth = dot(ray, view.forward);
                    if (!(depth > view.near_plane)) return std::nullopt;
                    return scale(ray, 1.0F / depth);
                };
                const auto drawn_head = project(head);
                const auto drawn_tail = project(tail);
                const auto start = project(centre);
                const auto end = project(add(centre, vec(projectile.step)));
                if (drawn_head && drawn_tail && start && end) {
                    const auto drawn = normalized(sub(*drawn_head, *drawn_tail));
                    const auto travel = normalized(sub(*end, *start));
                    if (drawn && travel) {
                        ++kite_axis_samples_;
                        kite_axis_max_sine_ = std::max(kite_axis_max_sine_, static_cast<double>(length(cross(*drawn, *travel))));
                        if (dot(*drawn, *travel) < 0.0F) {
                            ++kite_axis_reversed_;
                            ++kites_head_trailing_;
                        } else {
                            ++kites_head_leading_;
                        }
                    }
                }
            }
            for (const std::uint32_t index : live::kite_indices) stream.indices.push_back(base + index);
        } else {
            // BP-06 to BP-09: the pill from B1 (front) to B2 with pointed ends, white.
            const V half = scale(backward, 0.5F * look->length);
            const V b1 = sub(centre, half);
            const V b2 = add(centre, half);
            const float width = presentation_constants::laser_width(look->width, laser_scales_.beam, normalized_view_z(view, centre));
            max_beam_width_ = std::max(max_beam_width_, width);
            if (!first_beam_depth_) first_beam_depth_ = std::array<float, 4>{
                dot(sub(centre, view.eye), view.forward), normalized_view_z(view, centre),
                laser_scales_.beam * normalized_view_z(view, centre) + 1.0F, width};
            const particles::Color white{1.0F, 1.0F, 1.0F, visibility->second.hide.opacity()};
            for (const auto& corner : live::beam_pill(b1, b2, axes.along, axes.side, width, look->slot)) {
                push(stream, corner.position, white, corner.u, corner.v);
            }
            for (const std::uint32_t index : live::beam_indices) stream.indices.push_back(base + index);
        }
        ++stream.quads;
        ++projectiles_drawn_;
        if (projectile.reflected) ++reflected_shots_drawn_[look->projectile];
        if (ability_projectiles_.contains(projectile.id) || barrage_projectiles_.contains(projectile.id)) ++ability_shots_drawn_[look->projectile];
    }
    if (only_models) settled_flights_.settle(pass, modelled_now_);
    live::retain_flying_projectiles(projectile_shooters_, presented_flights_.rows());
    projectile_shooters_.merge(new_shooters);
    return true;
}

bool BattleEffects::update_weaken_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units) {
    std::set<live::StatusParticle::Key> active_status;
    for (const auto& spawn_state : latest.ability_spawns()) {
        const auto names = status_particles_.find(spawn_state.type);
        if (names == status_particles_.end()) continue;
        for (const auto& status : live::status_particles(spawn_state, names->second)) {
            const auto pose = units(status.target());
            if (!pose) continue;
            active_status.insert(status.key);
            auto active = status_effects_.find(status.key);
            if (active == status_effects_.end()) {
                const auto birth = birth_; // the other effects of this frame keep theirs
                if (status.attached()) {
                    // AB-71: the object was made at the delivery, its lifetime before the entry ends, also when the unit is
                    // first shown later. An event of tick t is born at presented tick t - 1.
                    const auto* type = particle_type(*status.particle);
                    const double made = static_cast<double>(status.expires) - (type != nullptr ? type->lifetime_frames : 0U);
                    birth_ = static_cast<std::uint64_t>(std::max(0.0, std::ceil(made - 1.0 - clock_start_.value_or(0.0) - 1.0e-9)));
                }
                const auto count = effects_.size();
                if (!process_spawn(*status.particle, pose->position, {}, status.attached() ? "attached_status" : "weaken_status",
                                   latest.completed_tick())) return false;
                birth_ = birth;
                if (effects_.size() > count) {
                    effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
                    active = status_effects_.emplace(status.key, effects_.back().handle).first;
                }
            }
            if (active != status_effects_.end()) {
                particles::EmitterFrame frame; frame.origin = vec(pose->position);
                if (!registry_->set_frame(active->second, frame)) return false;
            }
        }
    }
    for (auto active = status_effects_.begin(); active != status_effects_.end();) {
        if (active_status.contains(active->first)) { ++active; continue; }
        for (auto& effect : effects_) if (effect.handle == active->second) effect.lifetime = effect.age;
        active = status_effects_.erase(active);
    }
    return true;
}

template <typename ViewFrame>
bool BattleEffects::draw_defence_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view) {
    // WLD-12: a point-defence zap draws its beam from the Crusader's bone nearest the shot to the shot's
    // position at the zap, for the handler's Laser_Beam_Frames logical frames.
    for (auto& entry : defence_batches_) entry.second.stream.clear();
    std::erase_if(defence_zaps_, [&](const DefenceZap& zap) {
        const auto type = types_.find(zap.type);
        const std::uint64_t frames = type == types_.end() ? 0U : type->second.defence.frames;
        return latest.completed_tick() >= zap.tick + frames;
    });
    for (const DefenceZap& zap : defence_zaps_) {
        const auto source = units(zap.shooter);
        const auto type = types_.find(zap.type);
        if (!source || type == types_.end()) continue;
        const auto& look = type->second.defence;
        if (look.texture.empty() || look.width <= 0.0F || look.bones.empty()) continue;
        const V b{static_cast<float>(zap.aim[0]), static_cast<float>(zap.aim[1]), static_cast<float>(zap.aim[2])};
        // WLD-12: the beam starts at the authored bone nearest the shot.
        std::optional<V> origin;
        float nearest = 0.0F;
        for (const auto& bone : look.bones) {
            const V point = vec(space::live_model_point(bone, source->position, source->yaw_degrees, source->roll_degrees, 1.0, source->pitch_degrees));
            const V gap = sub(b, point);
            const float distance = dot(gap, gap);
            if (!origin || distance < nearest) { origin = point; nearest = distance; }
        }
        auto& batch = defence_batches_[look.texture];
        if (batch.resource == 0) {
            particles::EmitterRenderPlan plan;
            plan.family = particles::RenderFamily::billboard;
            plan.blend_selector = 1; plan.program = "Engine/PrimAdditive.fx"; plan.technique = "t1";
            plan.blend = particles::Blend::additive; plan.phase = particles::DrawPhase::transparent;
            plan.depth_test = true; plan.depth_write = false; plan.drawable = true; plan.texture = look.texture;
            batch.resource = backend_->create_emitter(plan);
            if (batch.resource == 0) { failure_ = "laser defence beam " + look.texture + ": " + backend_->failure_cause(); return false; }
        }
        const V a = *origin;
        const auto direction = normalized(sub(b, a));
        if (!direction) continue;
        const auto axes = screen_axes(view, scale(add(a, b), 0.5F), *direction);
        const V side = scale(axes.side, look.width * 0.5F);
        auto& stream = batch.stream;
        const auto base = static_cast<std::uint32_t>(stream.vertices.size());
        push(stream, add(a, side), look.colour, 0.0F, 1.0F);
        push(stream, sub(a, side), look.colour, 1.0F, 1.0F);
        push(stream, add(b, side), look.colour, 0.0F, 0.0F);
        push(stream, sub(b, side), look.colour, 1.0F, 0.0F);
        for (const auto index : {0U, 1U, 2U, 1U, 3U, 2U}) stream.indices.push_back(base + index);
        ++stream.quads;
        ++defence_beams_drawn_;
    }
    for (auto& entry : defence_batches_) {
        if (entry.second.resource != 0) backend_->update_emitter(entry.second.resource, entry.second.stream);
    }
    return true;
}

// TBF-06..08: independent lightning geometry, lifetime and texture. `source` names the beam's record and seeds its bolts.
template <typename ViewFrame, typename Random>
bool BattleEffects::draw_lightning(HeroBeamLook::Lightning& lightning, const sim::EntityId source, const sim::EntityId target,
    const V& start, const V& end, const ViewFrame& view, Random& random) {
    if (lightning.name.empty() || lightning.count == 0) return true;
    const V delta = sub(end, start);
    const float distance = length(delta);
    if (distance > 0.0F) {
        if (lightning.batch.resource == 0) {
            particles::EmitterRenderPlan plan;
            plan.family = particles::RenderFamily::billboard;
            plan.blend_selector = 1; plan.program = "Engine/PrimAdditive.fx"; plan.technique = "t1";
            plan.blend = particles::Blend::additive; plan.phase = particles::DrawPhase::transparent;
            plan.depth_test = true; plan.depth_write = false; plan.drawable = true; plan.texture = lightning.texture;
            lightning.batch.resource = backend_->create_emitter(plan);
            if (lightning.batch.resource == 0) { failure_ = "beam lightning: " + backend_->failure_cause(); return false; }
        }
        auto& live = lightning.sources[source];
        if (live.target != target) { live = {}; live.target = target; }
        // FD-74: bolt ages and creation intervals use the scene step, without the shader time wrap.
        const double now = healing_presented_tick_ * space::effect_clock_seconds_per_tick;
        std::erase_if(live.bolts, [&](const auto& bolt) { return now - bolt.born > bolt.lifetime; });
        if (now > live.sampled && now >= live.next && live.bolts.size() < lightning.count
            && (lightning.replace_faded || live.created < lightning.count)) {
            HeroBeamLook::Lightning::Bolt bolt;
            const auto key = static_cast<std::uint64_t>(source) * 65537U + live.created * 17ULL;
            bolt.born = now;
            bolt.lifetime = std::max(0.0F, lightning.fade_min + random(key) * (lightning.fade_max - lightning.fade_min));
            bolt.width = lightning.width_min + random(key + 1) * (lightning.width_max - lightning.width_min);
            bolt.phase = random(key + 2) * 6.283185307F;
            bolt.start = start; bolt.end = end;
            const auto basis = screen_axes(view, scale(add(start, end), 0.5F), scale(delta, 1.0F / distance));
            bolt.side = basis.side; bolt.normal = cross(scale(delta, 1.0F / distance), basis.side);
            // Normalized midpoint path; resource guards bound malformed mod data,
            // independently of any retail definition's values (TBF-08).
            bolt.points = {{0.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}};
            float amplitude = std::max({lightning.displacement[0], lightning.displacement[1], lightning.displacement[2]}) * distance;
            for (std::uint32_t level = 0; level < 16 && amplitude > 0.0001F && amplitude >= lightning.detail; ++level) {
                std::vector<V> refined;
                refined.reserve(bolt.points.size() * 2 - 1);
                for (std::size_t point = 0; point + 1 < bolt.points.size(); ++point) {
                    refined.push_back(bolt.points[point]);
                    auto middle = scale(add(bolt.points[point], bolt.points[point + 1]), 0.5F);
                    const auto noise = key + level * 104729ULL + point * 3ULL;
                    const float attenuation = std::ldexp(1.0F, -static_cast<int>(level));
                    middle.x += (random(noise) - 0.5F) * lightning.displacement[0] * attenuation;
                    middle.y += (random(noise + 1) - 0.5F) * lightning.displacement[1] * attenuation;
                    middle.z += (random(noise + 2) - 0.5F) * lightning.displacement[2] * attenuation;
                    refined.push_back(middle);
                }
                refined.push_back(bolt.points.back()); bolt.points = std::move(refined);
                amplitude *= 0.5F;
            }
            live.bolts.push_back(std::move(bolt)); ++live.created; ++lightning.bolts_created;
            live.next = now + std::max(0.0F, lightning.interval_min + random(key + 3) * (lightning.interval_max - lightning.interval_min));
        }
        live.sampled = now;
        for (const auto& bolt : live.bolts) {
            const float age = static_cast<float>(std::max(0.0, now - bolt.born));
            const float fade = bolt.lifetime > 0.0 ? static_cast<float>(std::clamp((now - bolt.born) / bolt.lifetime, 0.0, 1.0)) : 1.0F;
            const particles::Color colour{
                lightning.start.x + (lightning.end.x - lightning.start.x) * fade,
                lightning.start.y + (lightning.end.y - lightning.start.y) * fade,
                lightning.start.z + (lightning.end.z - lightning.start.z) * fade,
                lightning.start.w + (lightning.end.w - lightning.start.w) * fade};
            const float born_distance = length(sub(bolt.end, bolt.start));
            const auto point_at = [&](const std::size_t index) {
                if (index == 0) return start;
                if (index + 1 == bolt.points.size()) return end;
                const V point = bolt.points[index];
                const float angle = bolt.phase + 6.283185307F * (lightning.cycles * point.x * born_distance + lightning.rotations * age);
                const float spread = live::lightning_spread(point.y * born_distance, point.z * born_distance, point.x,
                    lightning.radius, lightning.cycles);
                const float y = (point.y * std::cos(angle) - point.z * std::sin(angle)) * spread;
                const float z = (point.y * std::sin(angle) + point.z * std::cos(angle)) * spread;
                auto centre = add(bolt.start, scale(sub(bolt.end, bolt.start), point.x));
                if (lightning.update_all) {
                    const float fraction = static_cast<float>(index) / static_cast<float>(bolt.points.size() - 1);
                    centre = add(centre, add(scale(sub(start, bolt.start), 1.0F - fraction), scale(sub(end, bolt.end), fraction)));
                }
                return add(centre, add(scale(bolt.side, y * born_distance), scale(bolt.normal, z * born_distance)));
            };
            for (std::size_t point = 0; point + 1 < bolt.points.size(); ++point) {
                const V a = point_at(point), b = point_at(point + 1);
                const auto tangent = normalized(sub(b, a));
                if (!tangent) continue;
                const V side = scale(screen_axes(view, scale(add(a, b), 0.5F), *tangent).side, bolt.width * 0.5F);
                auto& mesh = lightning.batch.stream;
                const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
                // TBF-09: U follows the bolt; V crosses its width and scrolls.
                const auto from = live::lightning_uv(bolt.points[point].x, distance, lightning.repeat, lightning.scroll, age);
                const auto to = live::lightning_uv(bolt.points[point + 1].x, distance, lightning.repeat, lightning.scroll, age);
                push(mesh, add(a, side), colour, from.u, from.v_near); push(mesh, sub(a, side), colour, from.u, from.v_far);
                push(mesh, add(b, side), colour, to.u, to.v_near); push(mesh, sub(b, side), colour, to.u, to.v_far);
                for (const auto index : {0U, 1U, 2U, 1U, 3U, 2U}) mesh.indices.push_back(first + index);
                ++mesh.quads; ++lightning.segments_drawn;
            }
            if (lightning.batch.stream.vertices.size() >= 4) {
                const auto& vertices = lightning.batch.stream.vertices;
                lightning.last_uv_ends = {vertices.front().u, vertices.front().v,
                    vertices[1].u, vertices[1].v, vertices.back().u, vertices.back().v};
            }
        }
        lightning.last_start = {start.x, start.y, start.z}; lightning.last_end = {end.x, end.y, end.z};
    }
    return true;
}

// The first authored bone the model has, else its root.
std::uint32_t BattleEffects::carrier_bone(const TypeLooks& looks, const std::vector<std::string>& bones) {
    for (const auto& name : bones)
        if (const auto bone = looks.named_bones.find(name); bone != looks.named_bones.end()) return bone->second;
    return looks.root_bone;
}

// WLAB-86: the owner particle of an ability, in the service that starts the ability. A unit the player cannot see shows none.
bool BattleEffects::start_land_abilities(const tactical::TacticalSnapshot& latest, const UnitLookup& units) {
    if (land_ability_looks_.empty()) return true;
    bool started = true;
    land_ability_starts_.visit(latest, {}, [&](const audio::LandAbilityCues::Sound sound, const tactical::LandAbilityCue& cue) {
        if (!started || sound != audio::LandAbilityCues::Sound::activate) return;
        const auto look = land_ability_looks_.find({cue.holder, cue.kind});
        const auto unit = look == land_ability_looks_.end() ? std::nullopt : units(cue.caster);
        if (!unit) return;
        const auto& particle = look->second.owner_particle;
        const auto birth = birth_; // the other effects of this frame keep theirs
        birth_ = static_cast<std::uint64_t>(std::max(0.0,
            std::ceil(static_cast<double>(cue.tick) - clock_start_.value_or(0.0) - 1.0e-9)));
        const ParticleType* type = particle_type(particle);
        if (type && type->model) {
            const auto looks = types_.find(unit->type);
            started = start_model_effect(cue.caster, particle, *type,
                looks == types_.end() ? 0U : carrier_bone(looks->second, look->second.owner_bones), latest.completed_tick());
        } else {
            started = start_land_cast(cue.caster, particle, look->second.owner_bones, units, latest.completed_tick());
        }
        birth_ = birth;
    });
    return started;
}

bool BattleEffects::start_model_effect(const sim::EntityId entity, const std::string& particle, const ParticleType& type,
    const std::uint32_t bone, const std::uint64_t tick) {
    // PS-45 and #370, as for a particle system: the detail setting admits the object, and one whose life is over is not made.
    if (!(registry_->detail().global > type.minimum_detail)) { ++detail_suppressed_["land_ability:" + particle]; return true; }
    if (due_ > birth_ && due_ - birth_ >= type.lifetime_frames) { ++expired_["land_ability:" + particle]; return true; }
    model_effects_.push_back({entity, bone, type.lifetime_frames, birth_, type.model, type.steps});
    ++model_effects_started_;
    const auto posed = contact_bones_ ? contact_bones_(entity, bone) : std::nullopt;
    if (!posed) return true;
    const auto object = live::effect_frame(posed->frame, live::effect_step(*type.steps, due_ > birth_ ? due_ - birth_ : 0U).scale);
    for (const auto& child : type.model->children) {
        const auto frame = particles::contact_world_frame(object, child.frame);
        const auto before = effects_.size();
        if (!process_spawn(particle + '/' + child.name, {frame.origin.x, frame.origin.y, frame.origin.z}, frame.basis, "land_ability",
                tick, entity, bone)) return false;
        if (effects_.size() == before) continue;
        auto& effect = effects_.back();
        effect.contact = LiveEffect::Contact{entity, bone, {}, frame, false, {}};
        effect.steps = type.steps;
        effect.in_model = child.frame;
    }
    return true;
}

bool BattleEffects::draw_model_effects(const UnitLookup& units) {
    std::erase_if(model_effects_, [&](const auto& effect) { return due_ > effect.born && due_ - effect.born >= effect.lifetime; });
    if (model_effects_.empty() && effect_mesh_batches_.empty()) return true;
    for (auto& entry : effect_mesh_batches_) entry.second.stream.clear();
    for (const auto& effect : model_effects_) {
        if (due_ < effect.born) continue; // a frame between two ticks: it and its carrier's light start with the next one
        const auto posed = units(effect.owner) && contact_bones_ ? contact_bones_(effect.owner, effect.bone) : std::nullopt;
        if (!posed || !posed->visible) continue;
        const auto step = live::effect_step(*effect.steps, due_ - effect.born);
        const auto frame = live::effect_frame(posed->frame, step.scale);
        const auto light = live::carried_light(step.light, unit_light_ ? unit_light_(effect.owner) : std::array<float, 3>{1.0F, 1.0F, 1.0F});
        if (!model_effect_first_light_) model_effect_first_light_ = light;
        for (const auto& mesh : effect.model->meshes) {
            auto& batch = effect_mesh_batches_[mesh.texture];
            if (batch.resource == 0) {
                batch.resource = backend_->create_emitter(effect_mesh_plan(mesh.texture));
                if (batch.resource == 0) { failure_ = "effect mesh " + mesh.texture + ": " + backend_->failure_cause(); return false; }
            }
            const auto first = batch.stream.vertices.size();
            const auto drawn = batch.stream.indices.size();
            live::append_effect_mesh(batch.stream, mesh, frame, light,
                healing_presented_tick_ / static_cast<double>(tactical::logical_frames_per_second), camera_frame_.position);
            for (auto corner = first; corner < batch.stream.vertices.size(); ++corner)
                model_effect_radius_ = std::max(model_effect_radius_, length(sub(batch.stream.vertices[corner].position, posed->frame.origin)));
            model_effect_triangles_ += (batch.stream.indices.size() - drawn) / 3U;
        }
        ++model_effect_frames_;
    }
    for (const auto& entry : effect_mesh_batches_) if (entry.second.resource != 0) backend_->update_emitter(entry.second.resource, entry.second.stream);
    return true;
}

// WLAB-87: the particle a handler hangs on its caster or its first victim when the bolts start. It follows the first authored
// bone the model has, else the root; a victim that is dead by then has it on its death clone.
bool BattleEffects::start_land_cast(const sim::EntityId entity, const std::string& particle, const std::vector<std::string>& bones,
    const UnitLookup& units, const std::uint64_t tick) {
    if (particle.empty()) return true;
    LiveEffect::Contact contact;
    contact.owner = entity;
    if (const auto unit = units(entity)) {
        contact.last.origin = vec(unit->position);
        const auto looks = types_.find(unit->type);
        if (looks != types_.end()) contact.bone = carrier_bone(looks->second, bones);
        if (const auto posed = contact_bones_ ? contact_bones_(entity, contact.bone) : std::nullopt) contact.last = posed->frame;
    } else {
        auto names = bones;
        names.emplace_back("root");
        std::optional<CloneBone> clone;
        for (const auto& name : names) {
            clone = clone_bones_ ? clone_bones_(entity, name) : std::nullopt;
            contact.clone_bone = name;
            if (!clone || clone->named) break;
        }
        if (!clone) return true; // nobody sees the victim
        contact.last = clone->bone.frame;
    }
    const auto& at = contact.last.origin;
    const auto before = effects_.size();
    if (!process_spawn(particle, {at.x, at.y, at.z}, contact.last.basis, "land_cast", tick, entity, contact.bone)) return false;
    if (effects_.size() > before) effects_.back().contact = std::move(contact);
    return true;
}

// WLAB-87: a running drain, Force lightning, hack or repair draws its lightning from the caster's bone to each victim's bone,
// or to the height a shot aims at where a model has no such bone. A dead victim's death clone takes the bolt over. When a cast
// ends, its bolts run out between the ends they had last; the end of a drain takes them away.
template <typename ViewFrame, typename Random>
bool BattleEffects::draw_land_beams(const tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view,
    Random& random) {
    if (land_beams_.empty()) return true;
    for (auto& [name, look] : land_beams_) { static_cast<void>(name); look.batch.stream.clear(); }
    bool started = true;
    land_cast_starts_.visit(latest.land_beams(), latest.completed_tick(), [&](const tactical::LandBeamView& first) {
        const auto look = land_casts_.find({first.holder, live::land_cast_form(first)});
        if (!started || look == land_casts_.end() || !units(first.caster)) return;
        started = start_land_cast(first.caster, look->second.owner_particle, look->second.owner_bones, units, latest.completed_tick())
            && start_land_cast(first.victim, look->second.target_particle, look->second.target_bones, units, latest.completed_tick());
    });
    if (!started) return false;
    std::set<sim::EntityId> active, running;
    for (const auto& beam : latest.land_beams()) {
        // One caster can hold several victims: a record of its own for each pair.
        const auto key = (beam.caster << 32U) ^ beam.victim;
        running.insert(key);
        if (!live::land_bolts_started(beam, latest.completed_tick())) continue;
        const auto source = units(beam.caster), target = units(beam.victim);
        const auto cast = land_casts_.find({beam.holder, live::land_cast_form(beam)});
        if (!source || cast == land_casts_.end()) continue;
        const auto& form = cast->second;
        const auto look = land_beams_.find(form.lightning);
        if (look == land_beams_.end() || look->second.name.empty()) continue;
        const auto end_of = [&](const sim::EntityId id, const UnitFrame& unit, const std::string& bone_name) {
            V point = vec(unit.position);
            const auto looks = types_.find(unit.type);
            if (looks == types_.end()) return point;
            const auto bone = looks->second.named_bones.find(bone_name);
            if (contact_bones_ && bone != looks->second.named_bones.end())
                if (const auto posed = contact_bones_(id, bone->second)) return V{posed->frame.origin};
            point.z += static_cast<float>(looks->second.target_height);
            return point;
        };
        V end;
        if (target) end = end_of(beam.victim, *target, form.target_bone);
        else {
            const auto clone = clone_bones_ ? clone_bones_(beam.victim, form.target_bone) : std::nullopt;
            if (!clone) continue; // hidden, or gone without a clone
            end = clone->bone.frame.origin;
            if (!clone->named)
                if (const auto type = entity_types_.find(beam.victim); type != entity_types_.end())
                    if (const auto looks = types_.find(type->second); looks != types_.end())
                        end.z += static_cast<float>(looks->second.target_height);
            ++land_beams_on_clones_;
        }
        const auto start = end_of(beam.caster, *source, form.source_bone);
        land_bolts_.insert_or_assign(key, LandBolts{form.lightning, beam.victim, start, end,
            beam.kind == tactical::AbilityKind::drain_life});
        active.insert(key);
        if (!draw_lightning(look->second, key, beam.victim, start, end, view, random)) return false;
        ++land_beams_drawn_;
    }
    for (auto row = land_bolts_.begin(); row != land_bolts_.end();) {
        if (active.contains(row->first)) { ++row; continue; }
        // The original lets a definition with Replace_Faded run for ever after a cast; ours ends it with the cast.
        auto& look = land_beams_.at(row->second.effect);
        const auto bolts = look.sources.find(row->first);
        if (running.contains(row->first) || row->second.drain || look.replace_faded || bolts == look.sources.end()
            || (bolts->second.created >= look.count && bolts->second.bolts.empty())) { row = land_bolts_.erase(row); continue; }
        active.insert(row->first);
        if (!draw_lightning(look, row->first, row->second.victim, row->second.start, row->second.end, view, random)) return false;
        ++row;
    }
    for (auto& [name, look] : land_beams_) {
        static_cast<void>(name);
        std::erase_if(look.sources, [&](const auto& entry) { return !active.contains(entry.first); });
        if (look.batch.resource != 0) backend_->update_emitter(look.batch.resource, look.batch.stream);
    }
    return true;
}

template <typename ViewFrame, typename Random>
bool BattleEffects::draw_ability_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view, Random& random) {
    std::set<sim::EntityId> active_energy;
    std::set<sim::EntityId> active_tractors;
    std::set<sim::EntityId> active_leeches;
    std::set<sim::EntityId> active_lasers;
    for (auto& look : hero_beams_) {
        look.batch.stream.clear();
        look.sparks.stream.clear();
        look.lightning.batch.stream.clear();
    }
    for (auto& [type, look] : leech_beams_) {
        static_cast<void>(type);
        look.batch.stream.clear(); look.sparks.stream.clear();
        look.lightning.batch.stream.clear();
    }
    // WHE-26/27: tracked endpoints follow the live poses; releasing the slot removes the beam.
    // Few units ever run a beam, so the ability is asked before the unit's frame is looked up.
    const auto beams = [](const auto& status) {
        return status.active && (status.kind == tactical::AbilityKind::energy_weapon || status.kind == tactical::AbilityKind::tractor_beam
            || status.kind == tactical::AbilityKind::leech_shields || status.kind == tactical::AbilityKind::super_laser);
    };
    for (const auto& instance : latest.instances()) {
        if (std::none_of(instance.abilities.begin(), instance.abilities.end(), beams)) continue;
        const auto source = units(instance.entity_id);
        if (!source) continue;
        const auto type = types_.find(instance.type_id);
        if (type == types_.end()) continue;
        for (const auto& status : instance.abilities) {
            if (!beams(status)) continue;
            // #6554 (WSPL-08/09): the SUPER_LASER beam exists from its fire stage; after the target left the world it
            // continues to the end point it last reached.
            const bool laser = status.kind == tactical::AbilityKind::super_laser;
            if (laser && status.laser_phase != tactical::LaserPhase::fired && status.laser_phase != tactical::LaserPhase::continuing) continue;
            const bool continuing = laser && status.laser_phase == tactical::LaserPhase::continuing;
            if (laser) active_lasers.insert(instance.entity_id);
            const auto target = continuing ? std::optional<UnitFrame>{} : units(status.target);
            const auto remembered = laser_endpoints_.find(instance.entity_id);
            const auto* stored = laser_point::usable(remembered != laser_endpoints_.end() ? &remembered->second : nullptr, status);
            if (!target && !(continuing && stored != nullptr)) continue;
            const auto beam = status.kind == tactical::AbilityKind::energy_weapon ? 0U
                : (status.kind == tactical::AbilityKind::leech_shields || status.kind == tactical::AbilityKind::super_laser) ? 2U : 1U;
            if (beam == 1) active_tractors.insert(instance.entity_id);
            auto origin = space::live_model_point(type->second.beam_origins[beam], source->position,
                source->yaw_degrees, source->roll_degrees, 1.0, source->pitch_degrees);
            bool origin_from_pose = false;
            if (contact_bones_ && type->second.beam_bones[beam]) {
                if (const auto bone = contact_bones_(instance.entity_id, *type->second.beam_bones[beam])) {
                    origin = {bone->frame.origin.x, bone->frame.origin.y, bone->frame.origin.z};
                    origin_from_pose = true;
                }
            }
            auto endpoint = target ? target->position : *stored;
            // WSPL-06: the super laser ends at the target object itself, never at a hardpoint.
            if (target && !laser) if (const auto target_type = types_.find(target->type); target_type != types_.end()
                && status.target_hardpoint < target_type->second.hardpoint_points.size()) {
                const auto point = vec(target_type->second.hardpoint_points[status.target_hardpoint]);
                // hardpoint_points are unit-frame points, already turned by the loader for the sim's aim.
                endpoint = space::live_unit_point({point.x, point.y, point.z}, target->position,
                    target->yaw_degrees, target->roll_degrees, target->pitch_degrees);
            }
            if (laser) {
                // A beam drawn before its fire stage would be a regression of the gate above.
                if (status.laser_phase == tactical::LaserPhase::aiming || status.laser_phase == tactical::LaserPhase::clip)
                    ++laser_beams_before_fire_;
                if (target) {
                    // WSPL-06: kept for use after the target is gone, for this use only.
                    laser_endpoints_[instance.entity_id] = laser_point::store(source->position, endpoint, status.laser_clip_tick);
                } else {
                    ++laser_continuation_beams_;
                    laser_continuation_ticks_.insert(latest.completed_tick());
                }
            }
            if (beam == 0 && !type->second.energy_owner_particle.empty()) {
                active_energy.insert(instance.entity_id);
                auto active = energy_owner_effects_.find(instance.entity_id);
                if (active == energy_owner_effects_.end()) {
                    const auto before = effects_.size();
                    const particles::Basis3 basis{};
                    if (!process_spawn(type->second.energy_owner_particle, origin, basis, "energy_owner", latest.completed_tick())) return false;
                    if (effects_.size() > before) {
                        effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
                        active = energy_owner_effects_.emplace(instance.entity_id, effects_.back().handle).first;
                    }
                }
                if (active != energy_owner_effects_.end()) {
                    particles::EmitterFrame frame; frame.origin = vec(origin);
                    if (!registry_->set_frame(active->second, frame)) return false;
                }
            }
            // WSPL-14: every frame of the beam attaches another copy of the owner particle at the muzzle; each
            // lives its own Particle_Lifetime_Frames.
            if (laser && !type->second.laser_owner_particle.empty()) {
                auto [last, first] = laser_particle_ticks_.try_emplace(instance.entity_id, latest.completed_tick());
                if (first || last->second != latest.completed_tick()) {
                    last->second = latest.completed_tick();
                    if (!process_spawn(type->second.laser_owner_particle, origin, particles::Basis3{}, "laser_owner",
                                       latest.completed_tick())) return false;
                    ++laser_particles_;
                }
            }
            if (beam == 2) {
                active_leeches.insert(instance.entity_id);
                auto active = leech_effects_.find(instance.entity_id);
                if (active == leech_effects_.end() && !type->second.leech_effect.empty()) {
                    const auto before = effects_.size();
                    const particles::Basis3 basis{};
                    if (!process_spawn(type->second.leech_effect, endpoint, basis, "shield_leech", latest.completed_tick())) return false;
                    if (effects_.size() > before) {
                        effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
                        active = leech_effects_.emplace(instance.entity_id, effects_.back().handle).first;
                    }
                }
                if (active != leech_effects_.end()) {
                    particles::EmitterFrame frame; frame.origin = vec(endpoint);
                    if (!registry_->set_frame(active->second, frame)) return false;
                }
            }
            auto& look = beam == 2 ? leech_beams_.at(instance.type_id) : hero_beams_[beam];
            look.last_source = *source;
            look.last_bind_origin = type->second.beam_origins[beam];
            look.last_origin_from_pose = origin_from_pose;
            if (!draw_lightning(look.lightning, instance.entity_id, status.target, vec(origin), vec(endpoint), view, random)) return false;
            if (look.texture.empty() || look.width <= 0) continue;
            if (look.batch.resource == 0) {
                particles::EmitterRenderPlan plan;
                plan.family = particles::RenderFamily::billboard;
                plan.blend_selector = 1; plan.program = "Engine/PrimAdditive.fx"; plan.technique = "t1";
                plan.blend = particles::Blend::additive; plan.phase = particles::DrawPhase::transparent;
                plan.depth_test = true; plan.depth_write = false; plan.drawable = true; plan.texture = look.texture;
                // WSPL-15: a mip chain would average the glow away on a line a few pixels wide; the addressing wraps, so
                // the copies of the segmented line join.
                plan.base_level_sampling = laser;
                plan.repeat_sampling = laser;
                look.batch.resource = backend_->create_emitter(plan);
                if (look.batch.resource == 0) { failure_ = "hero beam " + look.texture + ": " + backend_->failure_cause(); return false; }
            }
            const V a = vec(origin), b = vec(endpoint);
            const auto direction = normalized(sub(b, a));
            if (!direction) continue;
            const auto axes = screen_axes(view, scale(add(a, b), 0.5F), *direction);
            if (laser) {
                // WSPL-12/13: the segmented line. U runs along the beam and scrolls, V crosses its full width; no
                // travelling highlights.
                const V half = scale(axes.side, look.width * 0.5F);
                auto& mesh = look.batch.stream;
                for (const auto& tile : laser_line::tiles(length(sub(b, a)), look.width, latest.completed_tick(), look.frames)) {
                    const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
                    const V from = add(a, scale(*direction, tile.from)), to = add(a, scale(*direction, tile.to));
                    push(mesh, add(from, half), look.colour, tile.u_from, 0.0F);
                    push(mesh, sub(from, half), look.colour, tile.u_from, 1.0F);
                    push(mesh, add(to, half), look.colour, tile.u_to, 0.0F);
                    push(mesh, sub(to, half), look.colour, tile.u_to, 1.0F);
                    for (const auto index : {0U, 1U, 2U, 1U, 3U, 2U}) mesh.indices.push_back(first + index);
                    ++mesh.quads;
                    ++laser_beam_tiles_;
                }
                ++leech_beams_drawn_;
                continue;
            }
            // TBF-01/02: full world width; texture U crosses the line, V follows it.
            const V side = scale(axes.side, look.width * 0.5F);
            auto& stream = look.batch.stream;
            const auto base = static_cast<std::uint32_t>(stream.vertices.size());
            push(stream, add(a, side), look.colour, 0.0F, 1.0F);
            push(stream, sub(a, side), look.colour, 1.0F, 1.0F);
            push(stream, add(b, side), look.colour, 0.0F, 0.0F);
            push(stream, sub(b, side), look.colour, 1.0F, 0.0F);
            std::copy_n(stream.vertices.begin() + base, look.last_quad.size(), look.last_quad.begin());
            for (const auto index : {0U, 1U, 2U, 1U, 3U, 2U}) stream.indices.push_back(base + index);
            ++stream.quads;
            ++(beam == 0 ? energy_beams_drawn_ : beam == 2 ? leech_beams_drawn_ : tractor_beams_drawn_);
            if (beam != 0) {
                if (beam == 1) active_tractors.insert(instance.entity_id);
                auto [birth, inserted] = look.births.try_emplace(instance.entity_id,
                    std::pair{status.target, latest.completed_tick()});
                if (birth->second.first != status.target) {
                    birth->second = {status.target, latest.completed_tick()};
                    inserted = true;
                }
                const double elapsed = latest.completed_tick() >= birth->second.second
                    ? static_cast<double>(latest.completed_tick() - birth->second.second) : 0.0;
                // TBF-02/03: simple-line UVs do not scroll. Endpoint refresh and
                // animation service advance four small highlights toward the source.
                const double advances = 1.0 + elapsed * (look.frames != 0 ? 2.0 : 1.0);
                if (look.sparks.resource == 0) {
                    particles::EmitterRenderPlan plan;
                    plan.family = particles::RenderFamily::billboard;
                    plan.blend_selector = 1; plan.program = "Engine/PrimAdditive.fx"; plan.technique = "t1";
                    plan.blend = particles::Blend::additive; plan.phase = particles::DrawPhase::transparent;
                    plan.depth_test = true; plan.depth_write = false; plan.drawable = true;
                    plan.texture = "w_galaxy_dot.tga";
                    look.sparks.resource = backend_->create_emitter(plan);
                    if (look.sparks.resource == 0) { failure_ = "tractor highlights: " + backend_->failure_cause(); return false; }
                }
                const auto byte_tint = [](const float value) {
                    return static_cast<float>(static_cast<unsigned>(value * 0.7F * 255.0F)) / 255.0F;
                };
                const particles::Color tint{byte_tint(look.colour.x), byte_tint(look.colour.y),
                    byte_tint(look.colour.z), byte_tint(look.colour.w)};
                const V across = scale(axes.side, 1.75F);
                const V along = scale(*direction, 1.75F);
                for (const double start : {0.45, 0.70, 0.50, 0.89}) {
                    double fraction = std::fmod(start - advances / 50.0, 1.0);
                    if (fraction < 0.0) fraction += 1.0;
                    const V centre = add(a, scale(sub(b, a), static_cast<float>(fraction)));
                    auto& highlights = look.sparks.stream;
                    const auto first = static_cast<std::uint32_t>(highlights.vertices.size());
                    push(highlights, add(sub(centre, along), across), tint, 0.0F, 1.0F);
                    push(highlights, sub(sub(centre, along), across), tint, 1.0F, 1.0F);
                    push(highlights, add(add(centre, along), across), tint, 0.0F, 0.0F);
                    push(highlights, sub(add(centre, along), across), tint, 1.0F, 0.0F);
                    for (const auto index : {0U, 1U, 2U, 1U, 3U, 2U}) highlights.indices.push_back(first + index);
                    ++highlights.quads;
                    ++look.sparks_drawn;
                    if (start == 0.45) {
                        if (!inserted && look.last_spark_fraction != static_cast<float>(fraction)) ++look.moving_samples;
                        look.last_spark_fraction = static_cast<float>(fraction);
                    }
                }
            }
        }
    }
    std::erase_if(laser_endpoints_, [&](const auto& entry) { return !active_lasers.contains(entry.first); });
    std::erase_if(laser_particle_ticks_, [&](const auto& entry) { return !active_lasers.contains(entry.first); });
    if (!draw_defence_beams(latest, units, view)) return false;
    for (auto active = energy_owner_effects_.begin(); active != energy_owner_effects_.end();) {
        if (active_energy.contains(active->first)) { ++active; continue; }
        for (auto& effect : effects_) if (effect.handle == active->second) effect.lifetime = effect.age;
        active = energy_owner_effects_.erase(active);
    }
    std::erase_if(hero_beams_[1].births, [&](const auto& entry) { return !active_tractors.contains(entry.first); });
    for (auto active = leech_effects_.begin(); active != leech_effects_.end();) {
        if (active_leeches.contains(active->first)) { ++active; continue; }
        for (auto& effect : effects_) if (effect.handle == active->second) effect.lifetime = effect.age;
        active = leech_effects_.erase(active);
    }
    for (auto& [type, look] : leech_beams_) {
        static_cast<void>(type);
        std::erase_if(look.births, [&](const auto& entry) { return !active_leeches.contains(entry.first); });
        if (look.batch.resource != 0) backend_->update_emitter(look.batch.resource, look.batch.stream);
        if (look.sparks.resource != 0) backend_->update_emitter(look.sparks.resource, look.sparks.stream);
        std::erase_if(look.lightning.sources, [&](const auto& entry) { return !active_leeches.contains(entry.first); });
        if (look.lightning.batch.resource != 0) backend_->update_emitter(look.lightning.batch.resource, look.lightning.batch.stream);
    }
    for (auto& look : hero_beams_) {
        if (look.batch.resource != 0) backend_->update_emitter(look.batch.resource, look.batch.stream);
        if (look.sparks.resource != 0) backend_->update_emitter(look.sparks.resource, look.sparks.stream);
        std::erase_if(look.lightning.sources, [&](const auto& entry) { return !active_tractors.contains(entry.first); });
        if (look.lightning.batch.resource != 0) backend_->update_emitter(look.lightning.batch.resource, look.lightning.batch.stream);
    }
    return true;
}

bool BattleEffects::draw_projectiles(const tactical::TacticalSnapshot& previous, const tactical::TacticalSnapshot& latest,
                                     const double alpha, const UnitLookup& units, const FixedCamera& camera) {
    FrameTimer timer(measure_preparation_ ? &projectile_prepare_ms_ : nullptr, true);
    const View view = view_of(camera);
    const auto random = [](std::uint64_t key) {
        key ^= key >> 30; key *= 0xbf58476d1ce4e5b9ULL; key ^= key >> 27; key *= 0x94d049bb133111ebULL;
        return static_cast<float>((key ^ (key >> 31)) & 65535U) / 65535.0F;
    };
    if (!draw_flying_projectiles(previous, latest, alpha, view)) return false;
    if (!update_weaken_effects(latest, units)) return false;
    if (!draw_ability_beams(latest, units, view, random)) return false;
    if (!draw_land_beams(latest, units, view, random)) return false;
    if (!start_land_abilities(latest, units)) return false;
    max_kites_ = std::max<std::uint64_t>(max_kites_, kites_.stream.quads);
    max_beams_ = std::max<std::uint64_t>(max_beams_, beams_.stream.quads);
    timer.finish();
    for (Batch* target : {&kites_, &beams_}) {
        if (target->resource != 0) backend_->update_emitter(target->resource, target->stream);
    }
    return true;
}

void BattleEffects::note_ability_shots(const std::span<const platform::LiveTickEvents> reached,
                                       const tactical::TacticalSnapshot& latest, const SnapshotAt& snapshot_at) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    for (const platform::LiveTickEvents& record : reached) {
        if (ability_noted_through_ && record.tick <= *ability_noted_through_) continue;
        ability_noted_through_ = record.tick;
        // #862 (AB-66): a shot a weapon fired as its ability shot is the newest projectile of that
        // shooter and weapon in its tick's snapshot (the tick launches it in event order).
        const auto launched = snapshot_at ? snapshot_at(record.tick) : nullptr;
        for (const tactical::CombatEvent& event : record.combat_events) {
            if (event.kind != tactical::CombatEventKind::weapon_fired
                || (event.outcome & (tactical::fired_ability_shot | tactical::fired_maximum_firepower_shot | tactical::fired_barrage_shot | tactical::fired_lucky_shot)) == 0U) {
                continue;
            }
            const auto list = launched ? launched->projectiles() : latest.projectiles();
            const tactical::Projectile* shot = nullptr;
            for (const tactical::Projectile& projectile : list) {
                if (projectile.shooter != event.shooter || projectile.weapon != event.weapon
                    || ability_projectiles_.contains(projectile.id) || barrage_projectiles_.contains(projectile.id)) {
                    continue;
                }
                if (shot == nullptr || projectile.id > shot->id) shot = &projectile;
            }
            if (shot == nullptr) continue;
            auto& selected = (event.outcome & (tactical::fired_ability_shot | tactical::fired_maximum_firepower_shot | tactical::fired_lucky_shot)) != 0U
                ? ability_projectiles_ : barrage_projectiles_;
            selected.emplace(shot->id, record.tick);
            const ProjectileLook* look = look_of(*shot);
            ++ability_shots_fired_[look == nullptr ? std::string("<unknown weapon>") : look->projectile];
        }
    }
    std::erase_if(ability_projectiles_, [&](const auto& entry) {
        return entry.second + ability_projectile_memory < latest.completed_tick();
    });
    std::erase_if(barrage_projectiles_, [&](const auto& entry) {
        return entry.second + ability_projectile_memory < latest.completed_tick();
    });
}

} // namespace eawr::presentation::godot_backend
