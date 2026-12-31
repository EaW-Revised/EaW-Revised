#include "session_impl.hpp"
#include "native_action_shadow_data.hpp"
#include "native_actor_change_checkpoint.hpp"
#include "native_force_validation.hpp"
#include "emptied_transports.hpp"
#include "native_control_admission.hpp"
#include "native_production_admission.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/core/gc_ai_stats.hpp"
#include "eawr/core/gc_profile.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <variant>

namespace eawr::sim::galactic {
using session_detail::invalid;
using session_detail::ordered_births;
using session_detail::validate_native_force;
struct GalacticSession::NativeOutputPhase::State {
    Impl* owner{};
    std::atomic<bool> published{};
    bool fault_recorded{};
};
GalacticSession::NativeOutputPhase::NativeOutputPhase(std::unique_ptr<State> state) : state_(std::move(state)) {}
GalacticSession::NativeOutputPhase::~NativeOutputPhase() { state_->owner->native_output_published = nullptr; }
bool GalacticSession::NativeOutputPhase::published() const noexcept { return state_->published.load(std::memory_order_acquire); }
void GalacticSession::NativeOutputPhase::record_fault() noexcept {
    if (published() && !state_->fault_recorded) {
        if (state_->owner->native_post_publication_faults != std::numeric_limits<std::uint64_t>::max())
            ++state_->owner->native_post_publication_faults;
        state_->fault_recorded = true;
    }
}
core::Result<std::unique_ptr<GalacticSession::NativeOutputPhase>> GalacticSession::begin_native_output_phase() {
    if (impl_->failed || impl_->native_output_published)
        return invalid<std::unique_ptr<NativeOutputPhase>>("native output phase requires a healthy idle publication latch");
    auto state = std::make_unique<NativeOutputPhase::State>(); state->owner = impl_.get();
    auto token = std::unique_ptr<NativeOutputPhase>(new NativeOutputPhase(std::move(state)));
    impl_->native_output_published = &token->state_->published;
    return core::Result<std::unique_ptr<NativeOutputPhase>>::success(std::move(token));
}
void GalacticSession::note_native_output_published() noexcept {
    if (impl_->native_output_published) impl_->native_output_published->store(true, std::memory_order_release);
}
std::uint64_t GalacticSession::native_post_publication_faults() const noexcept { return impl_->native_post_publication_faults; }

void GalacticSession::Impl::record_actor(CensusObject row, NativeActorChange::Kind kind) {
    if (kind == NativeActorChange::Kind::created && row.combat_role == ActorCombatRole::unavailable
        && production && production->nested_creation) {
        const auto& types = production->nested_creation->types;
        const auto fact = std::lower_bound(types.begin(), types.end(), row.current_type,
            [](const auto& value, auto key) { return value.type < key; });
        if (fact != types.end() && fact->type == row.current_type && fact->combat_role != ActorCombatRole::unavailable) {
            row.combat_role = fact->combat_role; row.abilities = fact->abilities; row.garrison = false;
        }
    }
    const auto at = actor_records.find(row.id);
    if (kind == NativeActorChange::Kind::changed && at != actor_records.end()) {
        row.story_prevent_ai_usage = at->second.story_prevent_ai_usage;
        row.story_prefer_ground = at->second.story_prefer_ground;
        if (at->second == row) return;
    }
    if (ability_host && (at == actor_records.end() || at->second.owner != row.owner || at->second.planet != row.planet
        || at->second.current_type != row.current_type || at->second.dead != row.dead || at->second.delete_pending != row.delete_pending))
        ++ability_input_generation;
    actor_records.insert_or_assign(row.id, row);
    refresh_control_actor(row);
    refresh_ability_actor(row);
    update_victory_actor(row); // WGS-24: sparse qualified lifecycle/current-type write.
    published_actor_records.reset();
    invalidate_observer_projection();
    if (income) {
        const auto& types = income->inputs.types;
        const auto type = std::lower_bound(types.begin(), types.end(), row.original_type,
            [](const auto& value, auto id) { return value.type < id; });
        if (type != types.end() && type->type == row.original_type && (type->mining || type->gambling))
            reconcile_income_source_order();
    }
    dirty[static_cast<std::size_t>(StateSection::census)] = true;
    if (native_actor_changes_handler) {
        pending_actor_changes.push_back({kind, row.id, kind == NativeActorChange::Kind::created ? row.generated_source : 0, {}, {}, {}, {}, {}});
    }
}
void GalacticSession::Impl::relocate_actor(EntityId id, PlayerId owner, PlanetId planet, EntityId parent) {
    if (const auto at = actor_records.find(id); at != actor_records.end()) {
        auto row = at->second; row.owner = owner; row.planet = planet; row.container = parent;
        record_actor(row, NativeActorChange::Kind::changed);
    }
    if (movement_inputs) {
        const auto& rows = movement_inputs->contents;
        const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, auto key) { return row.container < key; });
        if (at != rows.end() && at->container == id)
            for (const auto& child : at->children) relocate_actor(child.id, owner, planet, id);
    }
}
void GalacticSession::Impl::record_fleet_shell(EntityId id, PlayerId owner, PlanetId planet) {
    // Without an actor owner (no census, no nested creation facts) a lone fleet-shell record would turn every
    // later combat-skip reader onto member records the session never had (#2880).
    if (!setup.census && !(production && production->nested_creation)) return;
    const auto type = production && production->nested_creation ? production->nested_creation->fleet_type : TypeId{};
    record_actor({id, type, owner, planet, planet, false, false, type, 0, ActorCombatRole::unavailable, {}, {}}, NativeActorChange::Kind::created);
}
void GalacticSession::Impl::lose_actor(EntityId id) {
    if (movement_inputs) {
        const auto& rows = movement_inputs->contents;
        const auto at = std::lower_bound(rows.begin(), rows.end(), id,
            [](const auto& row, auto key) { return row.container < key; });
        if (at != rows.end() && at->container == id)
            for (const auto& child : at->children) lose_actor(child.id);
    }
    if (noting_return_losses) if (const auto at = actor_records.find(id); at != actor_records.end())
        return_losses.insert_or_assign(id, at->second);
    if (!actor_records.erase(id)) return;
    lose_control_actor(id);
    lose_ability_actor(id);
    remove_victory_actor(id); // A loss is removal, never proof of an attributed leader kill.
    published_actor_records.reset(); dirty[static_cast<std::size_t>(StateSection::census)] = true;
    if (!native_actor_changes_handler) return;
    // #4039: a batch is delivered against the completed snapshot, which no longer holds this actor. Earlier
    // writes of it in the same batch (a generated fleet created and destroyed by one denied launch) are moot:
    // the owner never saw a birth to retire, and a retained actor only needs the loss.
    const auto stale = [id](const NativeActorChange& change) {
        return change.actor == id && change.kind != NativeActorChange::Kind::lost;
    };
    const bool born_here = std::any_of(pending_actor_changes.begin(), pending_actor_changes.end(),
        [id](const NativeActorChange& change) { return change.actor == id && change.kind == NativeActorChange::Kind::created; });
    std::erase_if(pending_actor_changes, stale);
    if (!born_here) pending_actor_changes.push_back({NativeActorChange::Kind::lost, id, 0, {}, {}, {}, {}, {}});
}
core::Result<void> GalacticSession::Impl::deliver_actor_changes() {
    if (pending_actor_changes.empty()) return core::Result<void>::success();
    auto changes = std::move(pending_actor_changes); pending_actor_changes.clear();
    if (!native_actor_changes_handler) return core::Result<void>::success();
    auto delivered = native_actor_changes_handler(*snapshot, changes);
    if (!delivered) stop(delivered.error());
    return delivered;
}
core::Result<void> GalacticSession::set_story_ai_usage(EntityId actor, std::optional<bool> prevent,
    std::optional<bool> prefer_ground) {
    auto& impl = *impl_;
    const auto at = impl.actor_records.find(actor);
    if (impl.failed || at == impl.actor_records.end() || (!prevent && !prefer_ground))
        return invalid<void>("story AI usage requires a live world actor and a write");
    if (!impl.native_replaying) {
        std::vector<std::uint8_t> bytes;
        detail::put_u64(bytes, actor);
        detail::put_u8(bytes, prevent ? (*prevent ? 2 : 1) : 0);
        detail::put_u8(bytes, prefer_ground ? (*prefer_ground ? 2 : 1) : 0);
        if (auto saved = append_native_effect(NativeEffectKind::story_ai_usage, std::move(bytes)); !saved) return saved;
    }
    if (prevent) at->second.story_prevent_ai_usage = prevent;
    if (prefer_ground) at->second.story_prefer_ground = prefer_ground;
    impl.published_actor_records.reset();
    impl.dirty[static_cast<std::size_t>(StateSection::census)] = true;
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::set_player_stance(const PlayerId player, const PlayerId other, const PlayerStance stance) {
    auto& impl = *impl_;
    if (impl.failed || !impl.control || player == other || stance > PlayerStance::enemy)
        return invalid<void>("player stance requires two players of the galaxy");
    const auto same = [&](const auto& row) { return row.player == player && row.other == other; };
    const auto relation = std::find_if(impl.control->relations.begin(), impl.control->relations.end(), same);
    if (relation == impl.control->relations.end()) return invalid<void>("player stance requires two players of the galaxy");
    if (!impl.native_replaying) {
        std::vector<std::uint8_t> bytes;
        detail::put_u32(bytes, player);
        detail::put_u32(bytes, other);
        detail::put_u8(bytes, static_cast<std::uint8_t>(stance));
        if (auto saved = append_native_effect(NativeEffectKind::player_stance, std::move(bytes)); !saved) return saved;
    }
    relation->allied = stance == PlayerStance::ally;
    impl.dirty[static_cast<std::size_t>(StateSection::control)] = true;
    if (impl.production && impl.production->nested_creation) {
        auto& rows = impl.production->nested_creation->relations;
        const auto row = std::find_if(rows.begin(), rows.end(), same);
        if (row != rows.end()) {
            row->enemy = stance == PlayerStance::enemy;
            impl.dirty[static_cast<std::size_t>(StateSection::production)] = true;
        }
    }
    impl.invalidate_observer_projection();
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::reset_player_stances() {
    auto& impl = *impl_;
    if (!impl.control || !impl.setup.control) return core::Result<void>::success();
    const auto neutral = [&](PlayerId id) {
        return std::any_of(impl.control->players.begin(), impl.control->players.end(),
            [&](const auto& row) { return row.player == id && row.neutral; });
    };
    const auto enemy_in = [](const std::optional<ProductionSetup>& production, PlayerId player, PlayerId other) {
        if (!production || !production->nested_creation) return false;
        for (const auto& row : production->nested_creation->relations)
            if (row.player == player && row.other == other) return row.enemy;
        return false;
    };
    for (const auto& start : impl.setup.control->relations) {
        if (start.player == start.other) continue;
        const bool enemy = enemy_in(impl.setup.production, start.player, start.other);
        if (!start.allied && !enemy && !neutral(start.player) && !neutral(start.other)) continue;
        const bool allied_now = std::any_of(impl.control->relations.begin(), impl.control->relations.end(),
            [&](const auto& row) { return row.player == start.player && row.other == start.other && row.allied; });
        if (allied_now == start.allied && enemy_in(impl.production, start.player, start.other) == enemy) continue;
        const auto stance = start.allied ? PlayerStance::ally : enemy ? PlayerStance::enemy : PlayerStance::neutral;
        if (auto reset = set_player_stance(start.player, start.other, stance); !reset) return reset;
    }
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::set_tutorial_player(const PlayerId player) {
    auto& impl = *impl_;
    if (impl.failed || !impl.control) return invalid<void>("the tutorial player must be a galaxy player");
    const auto row = std::find_if(impl.control->players.begin(), impl.control->players.end(),
        [&](const auto& candidate) { return candidate.player == player; });
    if (row == impl.control->players.end()) return invalid<void>("the tutorial player must be a galaxy player");
    if (row->tutorial) return core::Result<void>::success();
    row->tutorial = true;
    impl.dirty[static_cast<std::size_t>(StateSection::control)] = true;
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::change_actor_current_type(EntityId actor, TypeId type) {
    auto& impl = *impl_;
    const auto at = impl.actor_records.find(actor);
    if (impl.failed || !type || !impl.setup.census || at == impl.actor_records.end()
        || std::none_of(impl.setup.census->types.begin(), impl.setup.census->types.end(),
            [&](const auto& row) { return row.type == type; }))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "current_representation_type_change_unqualified"));
    auto row = at->second; row.current_type = type;
    // A type-owner change must supply fresh dispatch facts; never keep a former
    // carrier role or silently recreate its archived live ability state.
    row.combat_role = ActorCombatRole::unavailable;
    if (impl.production && impl.production->nested_creation) {
        const auto& types = impl.production->nested_creation->types;
        const auto fact = std::lower_bound(types.begin(), types.end(), type,
            [](const auto& value, auto key) { return value.type < key; });
        if (fact != types.end() && fact->type == type) row.combat_role = fact->combat_role;
    }
    // The live ability registry/service state follows representation writes. Retain
    // this qualified transition before mutation so fresh script hashes see it too.
    if (impl.ability_host && !impl.native_replaying) {
        std::vector<std::uint8_t> bytes; detail::put_u8(bytes, 1);
        detail::put_u64(bytes, actor); detail::put_u64(bytes, type); detail::put_u64(bytes, at->second.current_type);
        auto recorded = append_native_effect(NativeEffectKind::ability_lifecycle, std::move(bytes));
        if (!recorded) return recorded;
    }
    impl.record_actor(row, NativeActorChange::Kind::changed);
    impl.refresh_containing_fleet_combat_skip(actor);
    impl.refresh_snapshot();
    return impl.deliver_actor_changes();
}
core::Result<void> GalacticSession::apply_actor_stealth(EntityId owner, EntityId target, math::Fixed chance, bool apply) {
    auto& impl = *impl_;
    const auto at = impl.actor_records.find(owner);
    if (impl.failed || !owner || (target && target != owner) || at == impl.actor_records.end()
        || at->second.combat_role == ActorCombatRole::unavailable || !at->second.abilities.present)
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "actor_stealth_effect_unqualified"));
    auto row = at->second;
    if (apply) {
        row.abilities.combat_skip = true;
        row.abilities.evade_chance = std::clamp(chance, math::Fixed{}, math::Fixed::from_raw(math::Fixed::scale));
        row.abilities.self_target = true;
    } else {
        row.abilities.evade_chance = {};
        row.abilities.combat_skip = false;
        row.abilities.self_target = false;
    }
    impl.record_actor(row, NativeActorChange::Kind::changed);
    impl.refresh_containing_fleet_combat_skip(owner);
    impl.refresh_snapshot();
    return impl.deliver_actor_changes();
}
void GalacticSession::Impl::refresh_containing_fleet_combat_skip(EntityId actor) {
    auto parent = actor;
    for (unsigned depth = 0; parent && depth < 32; ++depth) {
        const auto at_parent = actor_records.find(parent);
        if (at_parent == actor_records.end()) break;
        if (fleets.contains(parent)) {
            refresh_fleet_combat_skip(parent); break;
        }
        parent = at_parent->second.container;
    }
}
void GalacticSession::Impl::declare_fresh_fleet_blocker(FleetId id) {
    // WGEP-24 / #8490: every fresh fleet constructs its starbase-cancel declaration as true, whichever
    // route created it (split, create, movement remnant, surface retreat), not only setup and production.
    if (!production || !production->fleet_blockers || !fleets.contains(id)) return;
    auto& rows = *production->fleet_blockers;
    const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, auto key) { return row.fleet < key; });
    if (at != rows.end() && at->fleet == id) return;
    rows.insert(at, {id, false, false, true});
    dirty[static_cast<std::size_t>(StateSection::production)] = true;
    refresh_fleet_combat_skip(id);
}
void GalacticSession::Impl::refresh_fleet_combat_skip(FleetId id) {
    if (!production || !production->fleet_blockers || !fleets.contains(id)) return;
    auto& blockers = *production->fleet_blockers;
    const auto blocker = std::find_if(blockers.begin(), blockers.end(), [&](const auto& row) { return row.fleet == id; });
    if (blocker == blockers.end()) return;
    const auto& value = registry.get<session_detail::FleetData>(fleets.at(id));
    auto skip = fleet_combat_skip(Fleet{id, value.owner, value.orbit, value.members}, actor_inputs(), movement_inputs.get());
    if (skip && blocker->skips_space_combat != skip.value()) {
        blocker->skips_space_combat = skip.value();
        dirty[static_cast<std::size_t>(StateSection::production)] = true;
    }
}
core::Result<void> GalacticSession::set_actor_garrison(EntityId id, bool value) {
    auto& impl = *impl_;
    const auto at = impl.actor_records.find(id);
    if (impl.failed || at == impl.actor_records.end())
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "actor_garrison_write_unqualified"));
    auto row = at->second; row.garrison = value;
    impl.record_actor(row, NativeActorChange::Kind::changed);
    impl.refresh_snapshot();
    return impl.deliver_actor_changes();
}
core::Result<void> GalacticSession::restore_actor_representations(std::span<const std::uint8_t> bytes) {
    // Every refusal names its reason after the stable prefix, so a test can tell which check refused.
    const auto refuse = [](std::string_view reason) { return core::Result<void>::failure(detail::diagnostic(
        diagnostic_codes::invalid_setup, "current_representation_restore_unqualified: " + std::string(reason))); };
    auto& impl = *impl_;
    if (impl.failed || !impl.setup.census || !impl.pending_actor_changes.empty()) return refuse("owner is not ready");
    if (bytes.size() < 4) return refuse("section is truncated");
    std::uint32_t size{};
    for (unsigned i = 0; i < 4; ++i) size |= std::uint32_t{bytes[i]} << (i * 8);
    if (size > bytes.size() - 4 || bytes.size() - 4 - size < 4) return refuse("section is truncated");
    const auto totals = bytes.subspan(4 + size);
    std::uint32_t count{};
    for (unsigned i = 0; i < 4; ++i) count |= std::uint32_t{totals[i]} << (i * 8);
    constexpr std::size_t total_width = 29, usage_width = 10;
    if (count > galactic_max_players || totals.size() < 4 + std::size_t{count} * total_width)
        return refuse("population totals are malformed");
    for (std::uint32_t i = 0; i < count; ++i) if (totals[4 + std::size_t{i} * total_width + 28] > 1)
        return refuse("population totals are malformed");
    // The world-owned story AI-usage facts follow the totals (u32 count, then id, prevent, prefer per row, ascending id).
    // The journal replay has already rebuilt them on this owner, so the saved facts must equal the live ones.
    const auto usage = totals.subspan(4 + std::size_t{count} * total_width);
    if (usage.size() < 4) return refuse("story AI-usage tail is missing (a census section from before the tail)");
    std::uint32_t usage_count{};
    for (unsigned i = 0; i < 4; ++i) usage_count |= std::uint32_t{usage[i]} << (i * 8);
    if (usage_count > galactic_max_objects || usage.size() != 4 + std::size_t{usage_count} * usage_width)
        return refuse("story AI-usage tail is malformed");
    const auto fact = [](std::uint8_t code) { return code == 0 ? std::optional<bool>{} : std::optional<bool>(code == 2); };
    auto live_usage = impl.actor_records.begin();
    const auto next_live = [&] {
        while (live_usage != impl.actor_records.end()
            && !live_usage->second.story_prevent_ai_usage && !live_usage->second.story_prefer_ground) ++live_usage;
    };
    next_live();
    for (std::uint32_t i = 0; i < usage_count; ++i) {
        const auto row = usage.subspan(4 + std::size_t{i} * usage_width, usage_width);
        std::uint64_t id{};
        for (unsigned b = 0; b < 8; ++b) id |= std::uint64_t{row[b]} << (b * 8);
        if (row[8] > 2 || row[9] > 2 || (!row[8] && !row[9])) return refuse("story AI-usage tail is malformed");
        if (live_usage == impl.actor_records.end() || live_usage->first != id
            || live_usage->second.story_prevent_ai_usage != fact(row[8]) || live_usage->second.story_prefer_ground != fact(row[9]))
            return refuse("story AI-usage facts differ from the live records");
        ++live_usage; next_live();
    }
    if (live_usage != impl.actor_records.end()) return refuse("story AI-usage facts differ from the live records");
    auto census = detail::decode_census(bytes.subspan(4, size));
    if (!census) return refuse("saved census is malformed");
    if (census->types != impl.setup.census->types || census->players != impl.setup.census->players
        || census->objects.size() != impl.actor_records.size()) return refuse("saved census differs from the owner's");
    auto existing = impl.actor_records.begin();
    for (const auto& row : census->objects) {
        const auto& before = existing->second;
        if (row.id != existing->first || row.original_type != before.original_type || row.owner != before.owner
            || row.planet != before.planet || row.container != before.container || row.dead != before.dead
            || row.delete_pending != before.delete_pending || row.generated_source == row.id
            || row.generated_source != before.generated_source
            || row.generated_source >= impl.next_id
            || (impl.ability_host && row.current_type != before.current_type) // live bindings must have replayed before script hashes
            || (!row.current_type && before.current_type)
            || (row.current_type && std::none_of(census->types.begin(), census->types.end(),
                [&](const auto& type) { return type.type == row.current_type; }))) return refuse("saved actor row differs from the owner's");
        ++existing;
    }
    // All references validate before mutation; restoration never dispatches births.
    for (auto& row : census->objects) {
        // The census rows carry no story facts; the validated tail says the live ones stand.
        auto& record = impl.actor_records.at(row.id);
        row.story_prevent_ai_usage = record.story_prevent_ai_usage; row.story_prefer_ground = record.story_prefer_ground;
        record = row;
        impl.refresh_control_actor(row);
    }
    impl.published_actor_records.reset();
    impl.invalidate_observer_projection();
    impl.dirty[static_cast<std::size_t>(StateSection::census)] = true;
    for (const auto& [id, handle] : impl.fleets) { (void)handle; impl.refresh_fleet_combat_skip(id); }
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
namespace session_detail {
core::Result<std::vector<GalacticSession::NativeActorChange>> ordered_births(std::span<const CensusObject> rows) {
    using Change = GalacticSession::NativeActorChange;
    std::map<EntityId, const CensusObject*> records;
    std::map<EntityId, std::uint8_t> visited;
    for (const auto& row : rows) records.emplace(row.id, &row);
    std::vector<Change> changes; changes.reserve(rows.size());
    const auto visit = [&](auto&& self, EntityId id, unsigned depth) -> bool {
        if (!records.contains(id)) return true; // an already constructed source
        auto& mark = visited[id];
        if (mark == 2) return true;
        if (mark == 1 || depth > 32) return false;
        mark = 1;
        const auto& row = *records.at(id);
        if (row.generated_source && !self(self, row.generated_source, depth + 1)) return false;
        mark = 2; changes.push_back({Change::Kind::created, id, row.generated_source, {}, {}, {}, {}, {}});
        return true;
    };
    for (const auto& row : rows) if (!visit(visit, row.id, 0))
        return invalid<std::vector<Change>>("current_representation_generated_source_cycle");
    return core::Result<std::vector<Change>>::success(std::move(changes));
}
core::Result<std::vector<EntityId>> validate_native_force(const GalacticSession::NativeProductionRequest& request,
    const GalacticSession::NativeForcePlacement& placement, EntityId frontier, std::size_t live_objects,
    const NestedCreationSetup& creation, const std::function<bool(EntityId)>& existing_source, const std::size_t object_bound) {
    using Result = core::Result<std::vector<EntityId>>;
    if (placement.next_id < frontier || placement.next_id >= std::numeric_limits<EntityId>::max()
        || placement.next_id - frontier > object_bound
        || live_objects > object_bound - (placement.next_id - frontier))
        return invalid<std::vector<EntityId>>("native creation exceeds the object frontier");
    std::set<EntityId> identities;
    std::map<EntityId, const CensusObject*> records;
    std::vector<EntityId> actors;
    const auto valid = [&](const CensusObject& object) {
        const auto bound = [&](TypeId type) {
            const auto at = std::lower_bound(creation.types.begin(), creation.types.end(), type,
                [](const auto& row, auto id) { return row.type < id; });
            return at != creation.types.end() && at->type == type;
        };
        if (object.id < frontier || object.id >= placement.next_id || !identities.insert(object.id).second
            || object.owner != request.player || object.planet != request.planet
            || !bound(object.original_type) || !bound(object.current_type)
            || object.combat_role > ActorCombatRole::squadron
            || object.abilities.evade_chance.raw() < 0 || object.abilities.evade_chance.raw() > math::Fixed::scale
            || (!object.abilities.present && (object.abilities.combat_skip || object.abilities.self_target || object.abilities.evade_chance.raw())))
            return false;
        if (object.original_type == request.type) actors.push_back(object.id);
        return true;
    };
    for (const auto& object : placement.originals) {
        if (!valid(object)) return invalid<std::vector<EntityId>>("native creation returned an invalid original identity");
        records.emplace(object.id, &object);
    }
    // CGS-10: a cleared structure was created, so the caller gets it, but nothing that stands may refer to it: it is not in `records`.
    for (const auto& object : placement.cleared_structures)
        if (!placement.clear_space_structures || !valid(object))
            return invalid<std::vector<EntityId>>("native creation returned an invalid cleared structure");
    if (identities.size() != placement.next_id - frontier)
        return invalid<std::vector<EntityId>>("native creation must describe every allocated identity");
    for (const auto& object : placement.originals)
        if (object.generated_source && ((!records.contains(object.generated_source) && !existing_source(object.generated_source)) || object.generated_source == object.id))
            return invalid<std::vector<EntityId>>("current_representation_generated_source_unqualified");
    if (auto ordered = ordered_births(placement.originals); !ordered) return Result::failure(ordered.error());
    for (const auto& object : placement.originals) {
        auto parent = object.container; unsigned depth{};
        while (records.contains(parent)) {
            if (parent == object.id || ++depth > 32)
                return invalid<std::vector<EntityId>>("current_representation_parent_cycle");
            parent = records.at(parent)->container;
        }
        if (parent && parent != request.planet)
            return invalid<std::vector<EntityId>>("current_representation_parent_unqualified");
    }
    const auto matches = [&](const FleetMember& member, EntityId parent) {
        if (!records.contains(member.id) || records.at(member.id)->container != parent) return false;
        const auto& actor = *records.at(member.id);
        if (actor.current_type == member.type) return true;
        const auto role = std::lower_bound(creation.types.begin(), creation.types.end(), member.type,
            [](const auto& row, auto id) { return row.type < id; });
        return role != creation.types.end() && role->type == member.type && role->role == NestedCreationRole::squadron
            && actor.original_type == member.type && actor.current_type == creation.squadron_type;
    };
    for (const auto& fleet : placement.fleets) {
        if (!records.contains(fleet.id) || fleet.owner != request.player || fleet.orbit != request.planet)
            return invalid<std::vector<EntityId>>("native creation returned an invalid fleet");
        if (records.at(fleet.id)->current_type != creation.fleet_type || records.at(fleet.id)->container != request.planet)
            return invalid<std::vector<EntityId>>("current_representation_fleet_constructor_unqualified");
        for (const auto& member : fleet.members) if (!matches(member, fleet.id))
            return invalid<std::vector<EntityId>>("native creation returned an unresolved member");
    }
    for (const auto& row : placement.contents) {
        if (!records.contains(row.container)) return invalid<std::vector<EntityId>>("native creation returned an unresolved container");
        for (const auto& child : row.children) if (!matches(child, row.container))
            return invalid<std::vector<EntityId>>("native creation returned an unresolved child");
    }
    for (const auto& row : placement.landed) if (!matches({row.id, row.type}, request.planet) || row.owner != request.player)
        return invalid<std::vector<EntityId>>("native creation returned an invalid landed actor");
    for (const auto& row : placement.structures) if (!matches({row.id, row.type}, request.planet) || row.owner != request.player)
        return invalid<std::vector<EntityId>>("native creation returned an invalid structure");
    std::sort(actors.begin(), actors.end());
    return Result::success(std::move(actors));
}
}
void GalacticSession::set_native_production_handler(NativeProductionHandler handler) {
    impl_->native_production_handler = std::move(handler);
}
core::Result<session_detail::NativeProductionAdmission> session_detail::prepare_native_production(
    const GalacticSession::NativeProductionRequest& request, const ProductionSetup& state, const PlayerEconomySetup& economy,
    std::span<const Planet> planets, std::span<const Fleet> fleets, std::span<const PopulationTotal> population, bool census,
    const IncomeSetup* sources, EntityId frontier, std::size_t live_objects, std::span<const TypeId> local_unlocks,
    std::span<const ControlPlayer> control_players) {
    using Result = core::Result<NativeProductionAdmission>;
    auto planet = std::lower_bound(state.planets.begin(), state.planets.end(), request.planet,
        [](const auto& row, auto id) { return row.planet < id; });
    auto player = std::lower_bound(state.players.begin(), state.players.end(), request.player,
        [](const auto& row, auto id) { return row.player < id; });
    if (planet == state.planets.end() || planet->planet != request.planet || player == state.players.end()
        || player->player != request.player || player->human)
        return invalid<NativeProductionAdmission>("native production requires its AI player and planet");
    const auto index = static_cast<std::size_t>(player - state.players.begin());
    auto original = std::lower_bound(planet->offers.begin(), planet->offers.end(), request.type,
        [](const auto& row, auto id) { return row.type < id; });
    if (original == planet->offers.end() || original->type != request.type) return Result::success({});
    auto prepared = prepared_production_offer(*original, sources,
        planets, request.planet, request.player);
    if (!prepared) return Result::failure(prepared.error());
    auto& offer = prepared.value();
    // The native request has its own ledger payment route. Reuse content,
    // ownership and population gates without pretending it is a human order.
    const auto owner = std::lower_bound(planets.begin(), planets.end(), request.planet, [](const auto& row, auto id) { return row.id < id; })->owner;
    if (std::any_of(control_players.begin(), control_players.end(), [&](const auto& row) { return row.player == owner && row.tutorial; }))
        offer.seconds = math::Fixed::from_raw(5 * math::Fixed::scale); // WST-146: the planet owner is the tutorial player
    // WGEP-27/28: ledger payment is explicit; the AI never adopts human queue limits.
    const auto admission = native_production_admission({state, *planet, *player, economy.players[index],
        fleets, owner, census ? &population[index] : nullptr,
        frontier, live_objects, nullptr, local_unlocks}, &offer, offer.domain);
    return Result::success({admission, static_cast<std::size_t>(planet - state.planets.begin()), index, offer, owner});
}
namespace {
// The live world's own admission decision for a native production request: its refreshed census, its live income gather (read in
// place: the gather is cached by generation, copying it per request was pure cost) and its identity frontier.
template <class SessionImpl>
core::Result<session_detail::NativeProductionAdmission> prepare_live_native_production(SessionImpl& impl,
    const GalacticSession::NativeProductionRequest& request) {
    const IncomeSetup* sources = impl.income ? &impl.live_income_inputs() : nullptr;
    return session_detail::prepare_native_production(request, *impl.production, *impl.economy,
        impl.sorted_planets(), impl.sorted_fleets(), impl.population, impl.setup.census.has_value(),
        sources, impl.next_id, impl.live_object_count, impl.corruption_local_unlocks(request.planet, request.player),
        impl.control ? std::span<const ControlPlayer>(impl.control->players) : std::span<const ControlPlayer>{});
}
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::admit_native_production(const NativeProductionRequest& request, const PartitionExecutor& executor) {
    using Result = core::Result<NativeProductionReceipt>;
    auto& impl = *impl_;
    if (impl.failed || !impl.production || !impl.economy || !impl.planets.contains(request.planet))
        return invalid<NativeProductionReceipt>("native production requires a live producer");
    if (auto* shadow = native_shadow()) return stage_native_production(*shadow, request, executor);
    if (auto refreshed = impl.refresh_population(executor); !refreshed) return Result::failure(refreshed.error());
    auto checked = prepare_live_native_production(impl, request);
    if (!checked) return Result::failure(checked.error());
    return start_native_production(request, checked.value());
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::commit_probed_native_production(
    const NativeProductionRequest& request, const PartitionExecutor& executor, const session_detail::NativeProductionAdmission& probed) {
    auto& impl = *impl_;
    if (impl.failed || !impl.production || !impl.economy || !impl.planets.contains(request.planet) || native_shadow() || !probed.offer
        || probed.admission != ProductionAdmission::allowed)
        return invalid<NativeProductionReceipt>("native production requires a live producer and its allowed probe");
    // The population refresh is the world's own state change and runs exactly as before; only the second decision is skipped.
    if (auto refreshed = impl.refresh_population(executor); !refreshed) return core::Result<NativeProductionReceipt>::failure(refreshed.error());
    if (impl.verify_cached_hash) {
        // Verification mode decides again on the live world and refuses any difference from the probe.
        auto again = prepare_live_native_production(impl, request);
        if (!again) return core::Result<NativeProductionReceipt>::failure(again.error());
        const auto& live = again.value();
        if (live.admission != probed.admission || live.planet_index != probed.planet_index || live.player_index != probed.player_index
            || live.owner != probed.owner || live.offer != probed.offer)
            throw std::runtime_error("galactic probed production admission differs from an independent recomputation");
    }
    return start_native_production(request, probed);
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::start_native_production(
    const NativeProductionRequest& request, const session_detail::NativeProductionAdmission& prepared) {
    using Result = core::Result<NativeProductionReceipt>;
    auto& impl = *impl_;
    auto& state = *impl.production;
    if (!prepared.offer) return Result::success({});
    const auto& offer = *prepared.offer;
    const auto owner = prepared.owner;
    auto planet = state.planets.begin() + static_cast<std::ptrdiff_t>(prepared.planet_index);
    if (prepared.admission != ProductionAdmission::allowed) return Result::success({prepared.admission, 0, offer.price});
    if (!impl.native_production_handler) return invalid<NativeProductionReceipt>("native production requires its ledger handler");
    if (!request.mark_cost || request.mark_cost->raw() < 0 || request.mark_cost->raw() > (std::int64_t{1} << 48)
        || request.mark_cost->raw() % math::Fixed::scale != 0)
        return invalid<NativeProductionReceipt>("native mark requires the resolved null-location integer type cost");
    const auto id = impl.next_id;
    if (auto marked = impl.native_production_handler({NativeProductionNotice::Kind::marked, request.player, id, *request.mark_cost, offer.price, offer.seconds, owner}); !marked)
        return Result::failure(marked.error());
    const bool can_advance_population = impl.native_population_schema && impl.population_memo_enabled
        && impl.population_projection_cache && !impl.population_stale
        && impl.population_key() == impl.population_projection_key;
    auto& queue = planet->queues[static_cast<std::size_t>(offer.domain)];
    queue.push_back({offer.type, request.player, id, offer.price, offer.seconds, offer.seconds,
        impl.clock.galactic_frame, production_frames(offer.seconds).value(), true});
    ++impl.next_id;
    impl.active_producers.insert(static_cast<std::size_t>(planet - state.planets.begin()));
    impl.population_stale = true;
    impl.population_pending_queue_projection = false;
    if (can_advance_population && session_detail::append_native_population_reservation(*impl.native_population_schema,
        request.planet, offer.type, *impl.population_projection_cache)) {
        impl.population_projection_key = impl.population_key();
        impl.population_pending_queue_projection = true;
    }
    impl.dirty[0] = impl.dirty[8] = true;
    const auto old = impl.snapshot->events();
    std::vector<GalacticEvent> events(old.begin(), old.end());
    events.push_back({impl.completed_tick, GalacticEventKind::production_started, {}, request.planet, id, request.type, GalacticRejectReason::none});
    impl.tell_scoring_production(ScoringNotice::Kind::production_begin, request.planet, request.type);
    impl.snapshot = impl.publish_native_snapshot(std::move(events));
    return Result::success({ProductionAdmission::allowed, id, offer.price, offer.seconds});
}

void GalacticSession::set_free_creation_handler(FreeCreationHandler handler) {
    free_creation_handler_ = std::move(handler);
}
core::Result<std::vector<EntityId>> GalacticSession::create_native_force(const NativeProductionRequest& request,
    const NativeForceBuilder& builder) {
    using Result = core::Result<std::vector<EntityId>>;
    auto& impl = *impl_;
    if (impl.failed || !builder || !impl.production || !impl.production->nested_creation || !impl.control || !impl.movement_inputs || !impl.setup.census
        || !impl.planets.contains(request.planet) || !request.type
        || std::none_of(impl.setup.players.begin(), impl.setup.players.end(), [&](const auto& p) { return p.player_id == request.player; }))
        return invalid<std::vector<EntityId>>("native creation requires qualified live placement services");
    if (auto* shadow = native_shadow()) return stage_native_force(*shadow, request, builder);
    auto staged = builder(*impl.snapshot, impl.next_id);
    if (!staged) return Result::failure(staged.error());
    const auto& placement = staged.value();
    // Prepared replay borrows final staged columns; source validation must stay monotonic (existence only).
    auto actors = validate_native_force(request, placement, impl.next_id, impl.live_object_count,
        *impl.production->nested_creation, [&](EntityId id) { return bool(impl.snapshot->current_type(id)); }, impl.live_object_bound);
    if (!actors) return actors;
    auto movement = std::make_shared<MovementSetup>(*impl.movement_inputs);
    note_native_output_published(); // due-hero reward writes live owners
    if (auto applied = apply_free_force(request, placement, *movement); !applied)
        return Result::failure(applied.error());
    if (auto told = impl.announce_native_force(request, placement, *movement); !told) return Result::failure(told.error());
    impl.movement_inputs = std::move(movement);
    // Immediate on purpose (#6933): while a native commit is open this publishes a view over the commit's staged publication
    // (the identity the shadows compare), which a deferred rebuild from the events could not reproduce.
    const auto old = impl.snapshot->events();
    impl.snapshot = impl.publish_native_snapshot({old.begin(), old.end()});
    if (auto delivered = impl.deliver_actor_changes(); !delivered) return Result::failure(delivered.error());
    return actors;
}
core::Result<void> GalacticSession::apply_free_force(const NativeProductionRequest& request,
    const NativeForcePlacement& placement, MovementSetup& movement) {
    // WGA-158: the live commit and magic replay both reach here after validation. The return
    // service consumes its own record, and secondary objects alone cannot replace a hero.
    if (request.plan_creation && free_creation_handler_ && std::ranges::any_of(placement.originals,
        [&](const auto& actor) { return actor.original_type == request.type; }))
        free_creation_handler_(request.type);
    return impl_->apply_native_force(request, placement, movement);
}
core::Result<void> GalacticSession::Impl::apply_native_force(const NativeProductionRequest& request, const NativeForcePlacement& placement, MovementSetup& movement) {
    auto& impl = *this;
    const auto at = std::lower_bound(impl.production->planets.begin(), impl.production->planets.end(), request.planet,
        [](const auto& row, auto id) { return row.planet < id; });
    const auto index = static_cast<std::size_t>(at - impl.production->planets.begin());
    impl.next_id = placement.next_id;
    impl.live_object_count += placement.originals.size();
    for (const auto& fleet : placement.fleets) impl.insert(fleet);
    // Reserved AI identities can arrive below an earlier batch's high water mark.
    // Blocker and orbit-link checks binary-search this table before publication.
    if (!placement.contents.empty()) {
        auto& rows = movement.contents;
        const auto previous = rows.size();
        rows.insert(rows.end(), placement.contents.begin(), placement.contents.end());
        const auto added = rows.begin() + static_cast<std::ptrdiff_t>(previous);
        const auto before = [](const auto& a, const auto& b) { return a.container < b.container; };
        std::sort(added, rows.end(), before);
        if (previous && before(*added, rows[previous - 1]))
            std::inplace_merge(rows.begin(), added, rows.end(), before);
    }
    auto& presence = impl.control->planets[index];
    presence.landed.insert(presence.landed.end(), placement.landed.begin(), placement.landed.end());
    at->landed_transports = static_cast<std::int64_t>(presence.landed.size());
    // CGS-10: the structures already there leave before this placement's own objects arrive.
    if (placement.clear_space_structures) impl.clear_control_structures(index, ProductionDomain::space);
    at->objects.insert(at->objects.end(), placement.structures.begin(), placement.structures.end());
    if (!placement.structures.empty() || placement.clear_space_structures) presence.special_control = placement.special_control;
    if (placement.ground_base) { presence.ground_base = *placement.ground_base; at->ground_level = placement.ground_base->level; }
    if (placement.starbase) {
        presence.starbase = *placement.starbase; at->space_level = placement.starbase->level;
        at->starbase_owner = placement.starbase->owner; at->starbase_type = placement.starbase_type;
    }
    impl.production_originals.insert(impl.production_originals.end(), placement.originals.begin(), placement.originals.end());
    // CRP-02: actual sources precede their generated children, regardless of ID order.
    const auto births = ordered_births(placement.originals).value(); // validated before world mutation
    std::map<EntityId, const CensusObject*> records;
    for (const auto& row : placement.originals) records.emplace(row.id, &row);
    for (const auto& birth : births) {
        impl.record_actor(*records.at(birth.actor), NativeActorChange::Kind::created);
    }
    impl.published_production_originals.reset();
    if (impl.production->fleet_blockers) for (const auto& fleet : placement.fleets) {
        // CRP-02: construction has now installed the actual actor flags and
        // payload tree. Qualified live predicates supersede original-type
        // defaults, including recursive stealth through container shells.
        const auto actual = fleet_combat_skip(fleet, impl.actor_inputs(), &movement);
        if (!actual) {
            // Constructor output is already committed; reject further service
            // rather than exposing a partially constructed session as playable.
            impl.failed = true;
            return core::Result<void>::failure(actual.error());
        }
        // A reserved AI identity can arrive below the last fleet's; a restore refuses a table out of fleet order.
        auto& blockers = *impl.production->fleet_blockers;
        blockers.insert(std::lower_bound(blockers.begin(), blockers.end(), fleet.id,
            [](const auto& row, auto key) { return row.fleet < key; }), {fleet.id, false, actual.value(), true});
    }
    impl.publish_surface_arrivals(request.planet, placement.landed);
    impl.population_stale = true;
    impl.invalidate_observer_projection();
    for (const auto section : {StateSection::session, StateSection::fleets, StateSection::fleet_control,
        StateSection::movement, StateSection::control, StateSection::census, StateSection::production})
        impl.dirty[static_cast<std::size_t>(section)] = true;
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::announce_native_force(const NativeProductionRequest& request, const NativeForcePlacement& placement,
    const MovementSetup& movement) {
    // One list keeps the order of the creation: each part's fleets link, then its construction, then the additional creation.
    std::size_t linked = 0;
    const auto link = [&](const std::size_t made) {
        for (; linked < std::min(made, placement.fleets.size()); ++linked) note_creation_link(placement.fleets[linked].id, &movement);
    };
    const bool builds = placement.announce_construction && construct_story_handler && !placement.constructed.empty();
    if (builds) {
        const auto owner = registry.get<session_detail::PlanetData>(planets.at(request.planet)).owner;
        for (const auto& made : placement.constructed) {
            link(made.fleets);
            ConstructStoryNotice notice{ConstructStoryNotice::Kind::built, owner, request.planet, made.type, {}, made.base_level != 0, 0};
            orbit_links.push_back(notice);
            if (!made.base_level) continue;
            notice.kind = ConstructStoryNotice::Kind::base_level; notice.level = made.base_level;
            orbit_links.push_back(notice);
        }
    }
    link(placement.fleets.size());
    return builds && !orbit_links_held ? deliver_orbit_links() : core::Result<void>::success(); // WST-33: a reward tells its own later
}

namespace {
thread_local std::weak_ptr<void> native_action_barrier_context;
}
struct GalacticSession::NativeActionBarrier::State {
    GalacticSession* world{};
    const void* owner{};
    std::vector<PlayerId> players;
    std::vector<std::unique_ptr<NativeActionShadow>> segments;
    std::size_t max_requests{}, actions{}, journal_entries{};
    std::optional<NativeEffectPhase> last_phase;
    bool prelude{true}, tail{}, finished{};
    std::map<PlayerId, std::shared_ptr<State>> independent_players;
    std::recursive_mutex mutex;
    std::atomic<bool> closing{};
    bool independent_committed{};
    bool provider_active{};
    std::size_t provider_savepoints{}, provider_rollbacks{};
    ~State() { while (!segments.empty()) segments.pop_back(); }
};
struct GalacticSession::NativeActionBarrier::ProviderSavepoint::Saved {
    std::shared_ptr<State> state;
    NativeActionShadow checkpoint;
    std::size_t segments{}, actions{}, journal_entries{};
    std::optional<NativeEffectPhase> last_phase;
    bool settled{};

    explicit Saved(std::shared_ptr<State> owner)
        : state(std::move(owner)), checkpoint(*state->segments.back()), segments(state->segments.size()),
          actions(state->actions), journal_entries(state->journal_entries), last_phase(state->last_phase) {}

    bool usable() const noexcept {
        return !settled && state->provider_active && !state->finished
            && native_action_barrier_context.lock().get() == state.get();
    }
    void discard() noexcept {
        // No new publication or allocation on the rollback path. The first
        // mutation detached the sparse shadow from checkpoint; later layers
        // own only this provider's writes and journal entries.
        while (state->segments.size() > segments) state->segments.pop_back();
        *state->segments.back() = checkpoint;
        state->actions = actions;
        state->journal_entries = journal_entries;
        state->last_phase = last_phase;
        state->provider_active = false;
        ++state->provider_rollbacks;
        settled = true;
    }
};
GalacticSession::NativeActionBarrier::ProviderSavepoint::ProviderSavepoint(std::unique_ptr<Saved> saved)
    : saved_(std::move(saved)) {}
GalacticSession::NativeActionBarrier::ProviderSavepoint::~ProviderSavepoint() {
    if (saved_->settled) return;
    if (saved_->usable()) saved_->discard();
    else {
        // Losing the owning thread/barrier is infrastructure misuse, not a
        // deterministic provider failure that may be silently retired.
        saved_->state->world->impl_->failed = true;
    }
}
core::Result<void> GalacticSession::NativeActionBarrier::ProviderSavepoint::commit() {
    if (!saved_->usable()) return invalid<void>("provider world savepoint requires its open owning barrier");
    saved_->state->provider_active = false;
    saved_->settled = true;
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::NativeActionBarrier::ProviderSavepoint::rollback() {
    if (!saved_->usable()) return invalid<void>("provider world rollback requires its open owning barrier");
    saved_->discard();
    return core::Result<void>::success();
}
core::Result<std::unique_ptr<GalacticSession::NativeActionBarrier::ProviderSavepoint>>
GalacticSession::NativeActionBarrier::begin_provider(PlayerId player) {
    using Result = core::Result<std::unique_ptr<ProviderSavepoint>>;
    if (!state_ || state_->finished || state_->provider_active || state_->tail || !state_->independent_players.empty()
        || native_action_barrier_context.lock().get() != state_.get())
        return invalid<std::unique_ptr<ProviderSavepoint>>("provider world savepoint requires its serial player barrier");
    if (auto selected = select_player(player); !selected) return Result::failure(selected.error());
    auto saved = std::make_unique<ProviderSavepoint::Saved>(state_);
    auto result = std::unique_ptr<ProviderSavepoint>(new ProviderSavepoint(std::move(saved)));
    state_->provider_active = true;
    ++state_->provider_savepoints;
    return Result::success(std::move(result));
}
struct GalacticSession::NativeActionBarrier::PlayerScope {
    std::shared_ptr<State> parent, selected;
    std::weak_ptr<void> previous;
    std::unique_lock<std::recursive_mutex> lock;
    PlayerScope(std::shared_ptr<State> owner, std::shared_ptr<State> player)
        : parent(std::move(owner)), selected(std::move(player)), previous(native_action_barrier_context), lock(selected->mutex) {
        if (parent->closing.load(std::memory_order_acquire)) throw std::logic_error("native player contexts are closed for canonical commit");
        native_action_barrier_context = selected;
    }
    ~PlayerScope() { native_action_barrier_context = previous; }
};
GalacticSession::NativeActionBarrier::NativeActionBarrier(std::shared_ptr<State> state) : state_(std::move(state)) {}
GalacticSession::NativeActionBarrier::~NativeActionBarrier() {
    if (native_action_barrier_context.lock().get() == state_.get()) native_action_barrier_context.reset();
    if (state_ && !state_->finished) {
        state_->world->impl_->failed = true;
        state_->world->impl_->native_barrier_active.store(false, std::memory_order_release);
    }
}
GalacticSession::NativeActionBarrier::State* GalacticSession::native_barrier() const noexcept {
    const auto context = native_action_barrier_context.lock();
    auto* state = static_cast<NativeActionBarrier::State*>(context.get());
    return state && state->owner == impl_.get() && !state->finished ? state : nullptr;
}
GalacticSession::NativeActionShadow* GalacticSession::native_shadow() const noexcept {
    auto* state = native_barrier();
    assert((state || !impl_->native_barrier_active.load(std::memory_order_acquire))
        && "native barrier reads and writes require its decision thread");
    return state && !state->segments.empty() ? state->segments.back().get() : nullptr;
}
bool GalacticSession::has_carried_conflict(const std::optional<std::uint64_t> after) const {
    if (after && impl_->repeated_rows_frontier == impl_->completed_tick) {
        const auto& changes = impl_->repeated_changes;
        const auto next = std::ranges::upper_bound(changes, *after, {}, &Impl::RepeatedChange::sequence);
        if (next != changes.end()) return next->carried_before;
    }
    if (!impl_->carried_conflicts.empty()) return true;
    const auto* shadow = native_shadow();
    return shadow && shadow->data_->orbit_conflict_pending;
}
std::uint64_t GalacticSession::next_native_invasion_id() const noexcept {
    if (const auto* shadow = native_shadow()) return shadow->next_native_invasion_id();
    return impl_->next_native_invasion;
}
struct GalacticSession::PreparedNotifications::Saved {
    NativeActorChangesHandler actors;
    NativeMovementListener movement;
    CreditNotificationHandler credits;
    NativeProductionOutcomeHandler outcomes;
    NativeProductionHandler production;
};
GalacticSession::PreparedNotifications::PreparedNotifications(GalacticSession& world)
    : world_(world), saved_(std::make_unique<Saved>()) {
    auto& impl = *world.impl_;
    saved_->actors = std::move(impl.native_actor_changes_handler); saved_->movement = std::move(impl.native_movement_listener);
    saved_->credits = std::move(impl.credit_notification_handler); saved_->outcomes = std::move(impl.native_production_outcome_handler);
    // The stage delivered the births and changes of what it decided, so those are not delivered again. A LOSS is different: the
    // world can remove an actor while it readmits (a landing consumes its fleet and units) without the stage having published
    // it, and a retained owner that never hears of the loss keeps an actor the world no longer has. Losses pass through; a loss
    // the owner already took is a no-op for it.
    impl.native_actor_changes_handler = {};
    if (saved_->actors) impl.native_actor_changes_handler = [real = saved_->actors, &impl](const GalacticSnapshot& snapshot,
            std::span<const NativeActorChange> changes) -> core::Result<void> {
        if (impl.correcting_refused_intent) return real(snapshot, changes);
        std::vector<NativeActorChange> lost;
        for (const auto& change : changes) if (change.kind == NativeActorChange::Kind::lost) lost.push_back(change);
        return lost.empty() ? core::Result<void>::success() : real(snapshot, lost);
    };
    impl.native_movement_listener = {};
    impl.credit_notification_handler = {}; impl.native_production_outcome_handler = {};
    // The lane's stage already ran the real mark (goal, funding, purchase row) when the AI decided; like the barrier replay,
    // the readmission asks for a payment that changes nothing (clearing it would refuse canonical production).
    saved_->production = std::move(impl.native_production_handler);
    impl.native_production_handler = [](const NativeProductionNotice&) { return core::Result<NativeProductionPayment>::success({}); };
}
GalacticSession::PreparedNotifications::~PreparedNotifications() {
    auto& impl = *world_.impl_;
    impl.native_actor_changes_handler = std::move(saved_->actors); impl.native_movement_listener = std::move(saved_->movement);
    impl.credit_notification_handler = std::move(saved_->credits); impl.native_production_outcome_handler = std::move(saved_->outcomes);
    impl.native_production_handler = std::move(saved_->production);
}
core::Result<void> GalacticSession::report_refused_native_intent(const NativeActionShadow::IntentRecord& intent) {
    if (!impl_->native_actor_changes_handler) return core::Result<void>::success();
    std::vector<NativeActorChange> correction;
    for (auto id = intent.first_id; id < intent.next_id; ++id)
        if (!impl_->actor_records.contains(id) && !impl_->fleets.contains(id))
            correction.push_back({NativeActorChange::Kind::lost, id, 0, {}, {}, {}, {}, {}});
    // What the stage moved: the units and fleets an order it admitted named. The world's rows of those, of a fleet's members
    // and of their contents stand. A fleet the stage emptied is reported too: the owner was told it was gone.
    std::vector<EntityId> named;
    if (const auto* control = std::get_if<NativeActionShadow::ControlRequest>(&intent.request); control && control->receipt.admitted) {
        named.push_back(control->object);
        if (control->kind == NativeActionShadow::ControlRequest::Kind::launch && control->target) named.push_back(control->target);
    }
    if (const auto* fleet = std::get_if<NativeActionShadow::FleetRequest>(&intent.request); fleet && fleet->receipt.admitted)
        std::visit([&named](const auto& payload) {
            if constexpr (requires { payload.fleet; }) named.push_back(payload.fleet);
            if constexpr (requires { payload.source; payload.target; }) { named.push_back(payload.source); named.push_back(payload.target); }
            if constexpr (requires { payload.members.begin(); })
                for (const auto& member : payload.members) {
                    if constexpr (requires { member.member; }) named.push_back(member.member);
                    else named.push_back(member);
                }
        }, fleet->payload);
    std::set<EntityId> seen;
    for (std::size_t at = 0; at < named.size(); ++at) {
        const auto id = named[at];
        if (!seen.insert(id).second) continue;
        if (impl_->actor_records.contains(id))
            correction.push_back({NativeActorChange::Kind::changed, id, 0, {}, {}, {}, {}, {}});
        if (const auto found = impl_->fleets.find(id); found != impl_->fleets.end())
            for (const auto& member : impl_->registry.get<session_detail::FleetData>(found->second).members) named.push_back(member.id);
        if (!impl_->movement_inputs) continue;
        const auto& rows = impl_->movement_inputs->contents;
        const auto found = std::lower_bound(rows.begin(), rows.end(), id,
            [](const auto& row, auto key) { return row.container < key; });
        if (found != rows.end() && found->container == id)
            for (const auto& child : found->children) named.push_back(child.id);
    }
    if (correction.empty()) return core::Result<void>::success();
    if (auto earlier = impl_->deliver_actor_changes(); !earlier) return earlier;
    impl_->pending_actor_changes = std::move(correction);
    impl_->correcting_refused_intent = true;
    auto delivered = impl_->deliver_actor_changes();
    impl_->correcting_refused_intent = false;
    return delivered;
}
core::Result<std::unique_ptr<GalacticSession::NativeActionBarrier>> GalacticSession::begin_native_barrier(
    std::span<const PlayerId> players, std::size_t max_requests) {
    return begin_native_barrier(players, max_requests, NativeBarrierOptions{});
}
core::Result<std::unique_ptr<GalacticSession::NativeActionBarrier>> GalacticSession::begin_native_barrier(
    std::span<const PlayerId> players, std::size_t max_requests, NativeBarrierOptions options) {
    using Result = core::Result<std::unique_ptr<NativeActionBarrier>>;
    if (!native_action_barrier_context.expired() || impl_->native_barrier_active.load(std::memory_order_acquire)
        || impl_->failed || !max_requests || max_requests > galactic_max_commands
        || !std::is_sorted(players.begin(), players.end()) || std::adjacent_find(players.begin(), players.end()) != players.end())
        return invalid<std::unique_ptr<NativeActionBarrier>>("native barrier requires one live owner, ordered players and bounded requests");
    if (players.empty()) return Result::success({});
    const auto root_requests = std::min<std::size_t>(max_requests, galactic_max_objects);
    auto root = options.overlay ? continue_native_actions(*options.overlay, root_requests, false, false)
                                : begin_native_actions(players.front(), root_requests);
    if (!root) return Result::failure(root.error());
    root.value().data_->movement_listener = impl_->native_movement_listener; root.value().data_->prelude = true;
    root.value().data_->max_requests = max_requests;
    // The replayed overlay records are not this window's requests: the window budget starts empty.
    if (options.overlay) root.value().data_->work.requests = 0;
    // The overlay carries its own invasion tallies (replayed invasions); the bare world's are the live ones.
    if (!options.overlay) {
        root.value().data_->invasion_records = impl_->native_invasions.size(); root.value().data_->invasion_transports = impl_->native_invasion_transport_count;
        root.value().data_->next_invasion = impl_->next_native_invasion; root.value().data_->invasions_enabled = impl_->native_invasions_enabled;
    }
    if (options.first_id || options.first_invasion) {
        const auto room = std::numeric_limits<std::uint64_t>::max() - galactic_max_objects;
        const auto id = options.first_id ? options.first_id : impl_->next_id;
        const auto invasion = options.first_invasion ? options.first_invasion : impl_->next_native_invasion;
        // A window whose identity block the caller already reserved starts inside it (below the world counter, at its end).
        const bool reserved = options.id_end && impl_->next_id == options.id_end && id < options.id_end;
        const bool reserved_invasion = options.invasion_end && impl_->next_native_invasion == options.invasion_end
            && invasion < options.invasion_end;
        if ((id < impl_->next_id && !reserved) || (invasion < impl_->next_native_invasion && !reserved_invasion)
            || id >= room || invasion >= room)
            return invalid<std::unique_ptr<NativeActionBarrier>>("native barrier identities must start at or above the live frontier");
        root.value().data_->first_id = root.value().data_->next_id = id;
        root.value().data_->first_invasion = root.value().data_->next_invasion = invasion;
    }
    root.value().data_->intent_sink = std::move(options.intent_sink);
    root.value().data_->free_players = options.lane;
    if (options.id_end || options.invasion_end) {
        if (options.id_end <= root.value().data_->next_id || options.invasion_end <= root.value().data_->next_invasion)
            return invalid<std::unique_ptr<NativeActionBarrier>>("native barrier identity blocks must lie above their first identity");
        root.value().data_->range_end = options.id_end; root.value().data_->invasion_range_end = options.invasion_end;
    }
    auto state = std::make_shared<NativeActionBarrier::State>();
    state->world = this; state->owner = impl_.get(); state->players.assign(players.begin(), players.end()); state->max_requests = max_requests;
    state->segments.push_back(std::make_unique<NativeActionShadow>(std::move(root).value()));
    if (!impl_->native_effects.empty() && impl_->native_effects.back().frontier == impl_->completed_tick)
        state->last_phase = impl_->native_effects.back().phase;
    auto barrier = std::unique_ptr<NativeActionBarrier>(new NativeActionBarrier(std::move(state)));
    impl_->native_barrier_active.store(true, std::memory_order_release);
    native_action_barrier_context = barrier->state_;
    return Result::success(std::move(barrier));
}
core::Result<void> GalacticSession::NativeActionBarrier::begin_players() {
    if (!state_ || state_->finished || native_action_barrier_context.lock().get() != state_.get())
        return invalid<void>("native player phase requires its active barrier and owning thread");
    if (!state_->prelude) return core::Result<void>::success();
    state_->prelude = false;
    return state_->world->advance_native_segment(false, 0);
}
core::Result<void> GalacticSession::NativeActionBarrier::begin_independent_players(
    const PartitionExecutor& executor, NativeActionShadow::IntentSink sink) {
    if (!state_ || state_->finished || !state_->prelude || !sink || !state_->independent_players.empty()
        || native_action_barrier_context.lock().get() != state_.get())
        return invalid<void>("independent players require the owning prelude and a joint decision sink");
    auto& world = *state_->world;
    const auto fail = [&](const core::Diagnostic& error) {
        world.impl_->failed = true; state_->finished = true;
        native_action_barrier_context.reset(); world.impl_->native_barrier_active.store(false, std::memory_order_release);
        return core::Result<void>::failure(error);
    };
    std::vector<NativeActionShadow> prelude; prelude.reserve(state_->segments.size());
    for (const auto& segment : state_->segments) prelude.push_back(*segment);
    // Prelude callbacks have already updated their canonical owners. Settle the
    // world once before freezing any sibling; old layers must not be inherited.
    native_action_barrier_context.reset(); world.impl_->native_barrier_active.store(false, std::memory_order_release);
    if (auto settled = world.commit_native_actions(prelude, true, true); !settled) return fail(settled.error());
    auto opened = world.begin_native_actions(state_->players.front(), std::min<std::size_t>(state_->max_requests, galactic_max_objects));
    if (!opened) return fail(opened.error());
    auto root = std::move(opened).value();
    root.data_->movement_listener = world.impl_->native_movement_listener;
    static_cast<void>(root.snapshot()); // freeze lazy publication before sharing any reads
    const auto first = root.next_entity_id(), first_invasion = root.next_native_invasion_id();
    const auto count = state_->players.size();
    const auto room = std::numeric_limits<std::uint64_t>::max() - galactic_max_objects;
    if (first >= room || first_invasion >= room || count - 1 > (room - 1 - first) / galactic_max_objects
        || count - 1 > (room - 1 - first_invasion) / galactic_max_objects)
        return fail(invalid<void>("native player identity blocks exceed the identity frontier").error());
    std::vector<std::shared_ptr<State>> children(count);
    for (std::size_t index = 0; index < count; ++index) {
        auto child = std::make_shared<State>(); child->world = &world; child->owner = state_->owner;
        child->players = {state_->players[index]}; child->max_requests = state_->max_requests;
        child->prelude = false;
        if (!world.impl_->native_effects.empty() && world.impl_->native_effects.back().frontier == world.impl_->completed_tick)
            child->last_phase = world.impl_->native_effects.back().phase;
        children[index] = std::move(child);
    }
    std::vector<std::optional<core::Diagnostic>> failures(count);
    auto prepared = executor.execute_phase("galactic-native-player-frontiers", tick_partition_count, [&](std::size_t partition) {
        const auto range = partition_range(partition, count);
        for (auto index = range.begin; index < range.end; ++index) {
            auto fork = root.fork_player(state_->players[index], first + index * galactic_max_objects,
                std::min<std::size_t>(state_->max_requests, galactic_max_objects), first_invasion + index * galactic_max_objects, sink);
            if (!fork) { failures[index] = fork.error(); continue; }
            fork.value().data_->max_requests = state_->max_requests;
            children[index]->segments.push_back(std::make_unique<NativeActionShadow>(std::move(fork).value()));
        }
    });
    if (!prepared) return fail(prepared.error());
    for (const auto& error : failures) if (error) return fail(*error);
    for (std::size_t index = 0; index < count; ++index) state_->independent_players.emplace(state_->players[index], std::move(children[index]));
    while (!state_->segments.empty()) state_->segments.pop_back();
    state_->segments.push_back(std::make_unique<NativeActionShadow>(std::move(root)));
    state_->prelude = false; state_->actions = state_->journal_entries = 0;
    native_action_barrier_context = state_; world.impl_->native_barrier_active.store(true, std::memory_order_release);
    return core::Result<void>::success();
}
core::Result<std::shared_ptr<void>> GalacticSession::NativeActionBarrier::player_scope(PlayerId player) {
    using Result = core::Result<std::shared_ptr<void>>;
    if (!state_ || state_->closing.load(std::memory_order_acquire))
        return invalid<std::shared_ptr<void>>("native player scope requires an open independent barrier");
    const auto found = state_->independent_players.find(player);
    if (found == state_->independent_players.end()) return invalid<std::shared_ptr<void>>("native player scope names an unprepared owner");
    try { return Result::success(std::make_shared<PlayerScope>(state_, found->second)); }
    catch (const std::exception& error) { return invalid<std::shared_ptr<void>>(error.what()); }
}
core::Result<void> GalacticSession::NativeActionBarrier::finish_independent_players(
    const std::function<core::Result<void>()>& commit) {
    if (!state_ || state_->finished || state_->independent_players.empty() || !commit
        || native_action_barrier_context.lock().get() != state_.get())
        return invalid<void>("native independent join requires its owning barrier, joined players and one ordered commit");
    // #4594: GCC 14 warns despite the non-null guard. The constructor-owned
    // state_ is never reassigned and retains State throughout this join.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
    const bool was_closing = state_->closing.exchange(true, std::memory_order_acq_rel);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
    if (was_closing)
        return invalid<void>("native independent join requires its owning barrier, joined players and one ordered commit");
    std::vector<std::unique_lock<std::recursive_mutex>> locks;
    std::size_t actions{}, journal_entries{};
    for (const auto& [player, child] : state_->independent_players) {
        static_cast<void>(player); locks.emplace_back(child->mutex);
        actions += child->actions; journal_entries += child->journal_entries;
    }
    auto& world = *state_->world;
    const auto fail = [&](const core::Diagnostic& error) {
        world.impl_->failed = true; state_->finished = true;
        native_action_barrier_context.reset(); world.impl_->native_barrier_active.store(false, std::memory_order_release);
        return core::Result<void>::failure(error);
    };
    if (actions > state_->max_requests || journal_entries >= std::numeric_limits<std::uint64_t>::max() - world.impl_->native_sequence)
        return fail(invalid<void>("native independent decisions exceeded the shared retention bound").error());
    native_action_barrier_context.reset(); world.impl_->native_barrier_active.store(false, std::memory_order_release);
    try {
        if (auto committed = commit(); !committed) return fail(committed.error());
    } catch (const std::exception& error) {
        return fail(invalid<void>(error.what()).error());
    }
    auto opened = world.begin_native_actions(state_->players.back(), std::min<std::size_t>(state_->max_requests, galactic_max_objects));
    if (!opened) return fail(opened.error());
    auto tail = std::move(opened).value(); tail.data_->tail = true; tail.data_->max_requests = state_->max_requests;
    tail.data_->movement_listener = world.impl_->native_movement_listener;
    while (!state_->segments.empty()) state_->segments.pop_back();
    state_->segments.push_back(std::make_unique<NativeActionShadow>(std::move(tail)));
    for (const auto& [player, child] : state_->independent_players) { static_cast<void>(player); child->finished = true; }
    state_->independent_committed = true; state_->tail = true; state_->actions = actions; state_->journal_entries = 0;
    if (!world.impl_->native_effects.empty() && world.impl_->native_effects.back().frontier == world.impl_->completed_tick)
        state_->last_phase = world.impl_->native_effects.back().phase;
    native_action_barrier_context = state_; world.impl_->native_barrier_active.store(true, std::memory_order_release);
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::NativeActionBarrier::select_player(PlayerId player) {
    if (!state_ || state_->finished || native_action_barrier_context.lock().get() != state_.get()
        || !state_->independent_players.empty() || !std::binary_search(state_->players.begin(), state_->players.end(), player))
        return invalid<void>("native barrier selection requires its admitted player and owning thread");
    if (state_->provider_active && state_->segments.back()->player() != player)
        return invalid<void>("settle the provider world savepoint before changing players");
    if (auto started = begin_players(); !started) return started;
    if (state_->tail || state_->segments.back()->player() == player) return core::Result<void>::success();
    auto next = state_->segments.back()->for_player(player, std::min<std::size_t>(state_->max_requests, galactic_max_objects));
    if (!next) return core::Result<void>::failure(next.error());
    next.value().data_->max_requests = state_->max_requests;
    state_->segments.push_back(std::make_unique<NativeActionShadow>(std::move(next).value()));
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::NativeActionBarrier::begin_turn() {
    if (!state_ || state_->finished || state_->provider_active || state_->prelude || !state_->independent_players.empty()
        || native_action_barrier_context.lock().get() != state_.get() || state_->segments.empty()
        || !state_->segments.back()->data_->free_players)
        return invalid<void>("native turn requires an active lane barrier that has left its prelude");
    if (!state_->tail) return core::Result<void>::success();
    state_->tail = false;
    auto next = state_->world->continue_native_actions(*state_->segments.back(),
        std::min<std::size_t>(state_->max_requests, galactic_max_objects), false, false);
    if (!next) return core::Result<void>::failure(next.error());
    next.value().data_->max_requests = state_->max_requests;
    state_->segments.push_back(std::make_unique<NativeActionShadow>(std::move(next).value()));
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::NativeActionBarrier::begin_tail() {
    if (!state_ || state_->finished || state_->provider_active || native_action_barrier_context.lock().get() != state_.get()
        || (!state_->independent_players.empty() && !state_->independent_committed))
        return invalid<void>("native tail requires its active barrier and owning thread");
    if (state_->tail) return core::Result<void>::success();
    if (auto started = begin_players(); !started) return started;
    state_->tail = true;
    return state_->world->advance_native_segment(true, 0);
}
core::Result<void> GalacticSession::NativeActionBarrier::commit() {
    gc_profile::Scope profile_scope(gc_profile::Phase::barrier_commit);
    if (!state_ || state_->finished || state_->provider_active || native_action_barrier_context.lock().get() != state_.get()
        || (!state_->independent_players.empty() && !state_->independent_committed))
        return invalid<void>("native commit requires its active barrier and owning thread");
    std::vector<NativeActionShadow> layers; layers.reserve(state_->segments.size());
    for (const auto& segment : state_->segments) layers.push_back(*segment);
    native_action_barrier_context.reset(); state_->finished = true;
    state_->world->impl_->native_barrier_active.store(false, std::memory_order_release);
    auto committed = state_->world->commit_native_actions(layers, true, true);
    if (!committed) state_->world->impl_->failed = true;
    return committed;
}
core::Result<void> GalacticSession::NativeActionBarrier::discard() {
    if (!state_ || state_->finished || state_->provider_active || !state_->independent_players.empty()
        || native_action_barrier_context.lock().get() != state_.get() || state_->world->impl_->failed) {
        // Which precondition failed (diagnostic): a barrier after the per-player join keeps its joined players.
        const std::string why = !state_ ? "no barrier" : state_->finished ? "finished" : state_->provider_active ? "provider active"
            : !state_->independent_players.empty() ? (state_->independent_committed ? "after the per-player join (tail)" : "inside the per-player phase")
            : native_action_barrier_context.lock().get() != state_.get() ? "not the owning thread's barrier" : "world failed";
        return invalid<void>("native phase discard requires its healthy unpublished serial barrier (" + why + ")");
    }
    native_action_barrier_context.reset(); state_->finished = true;
    state_->world->impl_->native_barrier_active.store(false, std::memory_order_release);
    while (!state_->segments.empty()) state_->segments.pop_back();
    return core::Result<void>::success();
}
const GalacticSession::NativeActionShadow* GalacticSession::NativeActionBarrier::view() const noexcept {
    // The same resolution as GalacticSession::native_shadow(), keyed by this barrier's world instead of a session.
    if (!state_) return nullptr;
    const auto context = native_action_barrier_context.lock();
    const auto* state = static_cast<const State*>(context.get());
    return state && state->owner == state_->owner && !state->finished && !state->segments.empty() ? state->segments.back().get() : nullptr;
}
GalacticSession::NativeActionBarrier::Work GalacticSession::NativeActionBarrier::work() const noexcept {
    Work result;
    if (!state_) return result;
    result.provider_savepoints = state_->provider_savepoints;
    result.provider_rollbacks = state_->provider_rollbacks;
    result.layers = state_->segments.size();
    for (const auto& segment : state_->segments) result.read_checkpoints += segment->data_->read_checkpoints;
    for (const auto& [player, child] : state_->independent_players) {
        static_cast<void>(player); result.layers += child->segments.size();
        for (const auto& segment : child->segments) result.read_checkpoints += segment->data_->read_checkpoints;
    }
    return result;
}
core::Result<GalacticSession::NativeActionShadow> GalacticSession::continue_native_actions(
    const NativeActionShadow& previous, std::size_t max_requests, bool immediate, bool tail) const {
    if (impl_->failed || previous.data_->owner != impl_.get() || !previous.player() || !max_requests || max_requests > galactic_max_objects)
        return invalid<NativeActionShadow>("native continuation requires its player owner and bounded requests");
    auto data = std::make_shared<NativeActionShadow::Data>(); const auto& before = *previous.data_;
    data->owner = before.owner; data->base = before.base; data->parent = previous.data_; data->player = before.player;
    data->destroys_other_forces = before.destroys_other_forces;
    data->system_hold = before.system_hold; data->human_takeovers = before.human_takeovers;
    data->inherit_reads(previous.data_);
    data->first_id = data->next_id = before.next_id; data->live_objects = before.live_objects; data->live_object_bound = before.live_object_bound; data->max_requests = max_requests;
    data->independent_player = before.independent_player; data->range_end = before.range_end;
    data->invasion_range_end = before.invasion_range_end; data->free_players = before.free_players;
    data->can_create = before.can_create; data->continuation = true; data->prelude = native_barrier() && native_barrier()->prelude; data->immediate_batch = immediate; data->tail = tail;
    data->graph = before.graph; data->movement = before.movement; data->observer_generation = before.observer_generation;
    data->population_schema = before.population_schema; data->income_schema = before.income_schema; data->fiscal_schema = before.fiscal_schema;
    data->base_income = before.base_income; data->income_edges = before.income_edges; data->movement_listener = before.movement_listener;
    data->production_projection = before.production_projection; data->population_projection = before.population_projection;
    data->population_stale = before.population_stale;
    data->invasion_records = before.invasion_records; data->invasion_transports = before.invasion_transports;
    data->first_invasion = data->next_invasion = before.next_invasion; data->intent_sink = before.intent_sink; data->invasions_enabled = before.invasions_enabled;
    data->publication = before.view();
    if (data->publication->victory()) data->victory = std::shared_ptr<const VictoryState>(data->publication, &*data->publication->victory());
    return core::Result<NativeActionShadow>::success(NativeActionShadow(std::move(data)));
}
core::Result<void> GalacticSession::advance_native_segment(bool tail, std::size_t actions) {
    auto* state = native_barrier();
    if (!state || actions > state->max_requests - std::min(state->actions, state->max_requests)) {
        impl_->failed = true;
        return invalid<void>("native barrier exhausted its ordered action bound");
    }
    auto& previous = *state->segments.back();
    // Ordinary writes reuse the current player's sparse frontier. Only an
    // immediate transaction or an explicit phase boundary freezes a new layer.
    if (!previous.data_->immediate_batch && previous.data_->prelude == state->prelude
        && previous.data_->tail == (tail || state->tail)) {
        state->actions += actions;
        return core::Result<void>::success();
    }
    auto next = continue_native_actions(previous, std::min<std::size_t>(state->max_requests, galactic_max_objects), false, tail || state->tail);
    if (!next) return core::Result<void>::failure(next.error());
    next.value().data_->max_requests = state->max_requests;
    state->actions += actions; state->segments.push_back(std::make_unique<NativeActionShadow>(std::move(next).value()));
    return core::Result<void>::success();
}
namespace {
// #6378: an immediate batch's staged AI-usage writes keep their places among its births when the ordered commit replays the
// births. The replayed tail of `pending` (from `replay_from`) is the batch's own notifications in order, without the staged
// writes; should it differ from the batch's list, the writes follow the replayed tail in their own order.
void keep_staged_ai_usage(std::vector<GalacticSession::NativeActorChange>& pending, std::size_t replay_from,
    std::span<const GalacticSession::NativeActorChange> staged) {
    using Change = GalacticSession::NativeActorChange;
    const auto usage = [](const Change& change) { return change.prevent_ai_usage || change.prefer_ground; };
    if (std::none_of(staged.begin(), staged.end(), usage)) return;
    std::vector<Change> merged, writes;
    auto replayed = replay_from;
    bool aligned = true;
    for (const auto& change : staged) {
        if (usage(change)) { merged.push_back(change); writes.push_back(change); continue; }
        if (replayed < pending.size() && pending[replayed].kind == change.kind && pending[replayed].actor == change.actor)
            merged.push_back(pending[replayed++]);
        else aligned = false;
    }
    if (!aligned || replayed != pending.size()) { pending.insert(pending.end(), writes.begin(), writes.end()); return; }
    pending.resize(replay_from);
    pending.insert(pending.end(), merged.begin(), merged.end());
}
} // namespace
core::Result<void> GalacticSession::deliver_native_shadow_changes(const NativeActionShadow& shadow, std::size_t first) {
    const auto changes = shadow.actor_changes().subspan(first);
    if (changes.empty() || !impl_->native_actor_changes_handler) return core::Result<void>::success();
    auto delivered = impl_->native_actor_changes_handler(*shadow.snapshot(), changes);
    if (!delivered) impl_->failed = true;
    return delivered;
}
core::Result<void> GalacticSession::publish_native_batch(const NativeActionShadow& shadow, bool actors_prepared, bool deliver_intents) {
    auto* state = native_barrier(); const auto* previous = native_shadow();
    if (!state || !previous || !shadow.data_->immediate_batch || !shadow.data_->continuation
        || shadow.data_->owner != impl_.get() || shadow.data_->base != impl_->snapshot.current()
        || shadow.data_->parent != previous->data_ || shadow.data_->first_id != previous->next_entity_id()
        || shadow.data_->player != previous->player() || shadow.data_->tail != state->tail || shadow.data_->prelude != state->prelude)
        return invalid<void>("immediate native batch is stale or belongs to another barrier");
    const auto requests = std::max<std::size_t>(1, shadow.work().requests);
    if (requests > state->max_requests - std::min(state->actions, state->max_requests)) {
        impl_->failed = true;
        return invalid<void>("immediate native batch exhausted its barrier retention bound");
    }
    // The ordinary immediate owner always publishes, even for an empty batch.
    shadow.data_->publication.reset();
    state->segments.push_back(std::make_unique<NativeActionShadow>(shadow));
    if (deliver_intents && shadow.data_->intent_sink)
        for (const auto& intent : shadow.data_->action_requests) shadow.data_->intent_sink(shadow.player(), intent);
    if (auto continued = advance_native_segment(false, requests); !continued) return continued;
    return actors_prepared ? core::Result<void>::success() : deliver_native_shadow_changes(shadow, 0);
}
core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::stage_native_fleet(
    NativeActionShadow& shadow, PlayerId player, const CommandPayload& payload, bool pending) {
    const auto first = shadow.actor_changes().size();
    auto result = shadow.admit_fleet(player, payload, pending);
    if (!result) return result;
    if (auto saved = impl_->journal_native_receipt(*this, NativeEffectKind::fleet, player, 0, 0, pending, &payload, result.value()); !saved)
        return core::Result<NativeFleetReceipt>::failure(saved.error());
    if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered) return core::Result<NativeFleetReceipt>::failure(delivered.error());
    if (auto continued = advance_native_segment(); !continued) return core::Result<NativeFleetReceipt>::failure(continued.error());
    return result;
}
core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::stage_native_launch(
    NativeActionShadow& shadow, PlayerId player, EntityId actor, FleetId target, bool pending) {
    const auto first = shadow.actor_changes().size();
    auto result = shadow.launch_transport(player, actor, target, pending);
    if (!result) return result;
    if (shadow.data_->last_admission_ran) {
        if (auto saved = impl_->journal_native_receipt(*this, NativeEffectKind::launch, player, actor, target, pending, nullptr, result.value()); !saved)
            return core::Result<NativeFleetReceipt>::failure(saved.error());
        if (result.value().admitted) if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered)
            return core::Result<NativeFleetReceipt>::failure(delivered.error());
    }
    if (auto continued = advance_native_segment(); !continued) return core::Result<NativeFleetReceipt>::failure(continued.error());
    return result;
}
core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::stage_native_land(
    NativeActionShadow& shadow, PlayerId player, FleetId fleet, bool pending) {
    const auto first = shadow.actor_changes().size();
    auto result = shadow.land_transports(player, fleet, pending);
    if (!result) return result;
    // An admitted hostile landing can dispatch a ground ability at ordered
    // commit without publishing surface changes in the shadow. Preserve its
    // place among staged effects so replay invokes that same live callback.
    if (result.value().admitted) {
        if (auto saved = impl_->journal_native_receipt(*this, NativeEffectKind::land, player, fleet, 0, pending, nullptr, result.value()); !saved)
            return core::Result<NativeFleetReceipt>::failure(saved.error());
    }
    if (shadow.data_->last_published) {
        if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered) return core::Result<NativeFleetReceipt>::failure(delivered.error());
    }
    if (auto continued = advance_native_segment(); !continued) return core::Result<NativeFleetReceipt>::failure(continued.error());
    return result;
}
core::Result<void> GalacticSession::stage_native_orbit_recheck(NativeActionShadow& shadow, PlayerId player, FleetId fleet) {
    const auto first = shadow.actor_changes().size();
    if (auto result = shadow.recheck_orbit(player, fleet); !result) return result;
    // As the commit's recheck_live_orbit writes it: the planet of a carried recheck, decided from the rows as they stood.
    if (auto saved = impl_->journal_native_receipt(*this, NativeEffectKind::orbit_recheck,
        player, fleet, shadow.fleet(fleet)->orbit, true, nullptr, {true, fleet}); !saved) return saved;
    if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered) return delivered;
    return advance_native_segment();
}
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::stage_native_actor_land(
    NativeActionShadow& shadow, PlayerId player, EntityId actor, PlanetId planet, bool pending, std::optional<std::uint32_t> live_landed) {
    const auto first = shadow.actor_changes().size();
    auto result = shadow.land_transport(player, actor, planet, pending, live_landed);
    if (!result) return result;
    if (auto saved = impl_->journal_native_receipt(*this, NativeEffectKind::actor_land, player, actor, planet, pending, nullptr, result.value().event); !saved)
        return core::Result<NativeTransportLandingReceipt>::failure(saved.error());
    if (shadow.data_->last_published) if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered)
        return core::Result<NativeTransportLandingReceipt>::failure(delivered.error());
    if (auto continued = advance_native_segment(); !continued) return core::Result<NativeTransportLandingReceipt>::failure(continued.error());
    return result;
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::stage_native_production(
    NativeActionShadow& shadow, const NativeProductionRequest& request, const PartitionExecutor& executor) {
    auto result = shadow.admit_production(request, executor, impl_->native_production_handler, impl_->corruption_local_unlocks(request.planet, request.player));
    if (!result) return result;
    if (auto continued = advance_native_segment(); !continued) return core::Result<NativeProductionReceipt>::failure(continued.error());
    return result;
}
core::Result<math::Fixed> GalacticSession::stage_native_credits(
    NativeActionShadow& shadow, PlayerId player, math::Fixed delta, math::Fixed multiplier, bool advance, bool record) {
    const auto before = shadow.credits(player);
    if (!before || !shadow.data_->base->player_economy()) return invalid<math::Fixed>("credit addition names a missing player");
    const auto& accounts = shadow.data_->base->player_economy()->players;
    const auto at = std::lower_bound(accounts.begin(), accounts.end(), player, [](const auto& row, auto id) { return row.player < id; });
    auto balance = adjusted_credits(*before, delta, shadow.credit_factor(player, multiplier), at->credit_cap);
    if (!balance) return balance;
    auto actual = math::subtract(balance.value(), *before);
    if (!actual) return actual;
    if (impl_->credit_notification_handler) {
        auto notified = impl_->credit_notification_handler({CreditNotification::Kind::windfall, player, balance.value(), actual.value(), {}});
        if (!notified) return core::Result<math::Fixed>::failure(notified.error());
    }
    const auto suppressed = shadow.data_->suppress_cash_request; shadow.data_->suppress_cash_request = !record;
    auto result = shadow.add_credits(player, delta, multiplier);
    shadow.data_->suppress_cash_request = suppressed;
    if (!result) return result;
    if (advance) if (auto continued = advance_native_segment(); !continued) return core::Result<math::Fixed>::failure(continued.error());
    return result;
}
core::Result<bool> GalacticSession::stage_native_production_finish(NativeActionShadow& shadow, EntityId build, bool salvage, math::Fixed multiplier) {
    using Result = core::Result<bool>;
    const auto before = shadow.snapshot();
    auto checked = session_detail::prepare_native_production_finish(*before->production(), before->planets(), build, salvage);
    if (!checked) return Result::failure(checked.error());
    const auto& prepared = checked.value();
    if (!prepared.cancel) return Result::success(false);
    auto refund = stage_native_credits(shadow, prepared.owner, session_detail::native_production_paid(prepared.entry), multiplier, false, false);
    if (!refund) return Result::failure(refund.error());
    const auto refund_view = shadow.snapshot(); // outcome notice sees the refund publication, before queue removal publishes
    auto row = refund_view->production()->planets[prepared.planet_index]; auto& queue = row.queues[prepared.domain_index];
    queue.erase(queue.begin() + static_cast<std::ptrdiff_t>(prepared.entry_index));
    if (prepared.entry_index == 0 && !queue.empty()) session_detail::native_production_start_next(queue, refund_view->production()->players, shadow.data_->base->clock().galactic_frame);
    shadow.data_->production_rows.insert_or_assign(row.planet, std::move(row)); shadow.data_->population_stale = true;
    shadow.data_->events.push_back({shadow.data_->base->completed_tick(), GalacticEventKind::production_cancelled, {},
        refund_view->production()->planets[prepared.planet_index].planet, prepared.entry.build_id, prepared.entry.type, GalacticRejectReason::none});
    shadow.data_->record_request(NativeActionShadow::Data::FinishRequest{build, salvage, multiplier});
    if (impl_->native_production_outcome_handler)
        impl_->native_production_outcome_handler({prepared.entry.builder, prepared.entry.build_id, 0, false});
    shadow.data_->publication.reset();
    if (auto continued = advance_native_segment(); !continued) return Result::failure(continued.error());
    return Result::success(true);
}
core::Result<std::vector<EntityId>> GalacticSession::stage_native_force(
    NativeActionShadow& shadow, const NativeProductionRequest& request, const NativeForceBuilder& builder) {
    using Result = core::Result<std::vector<EntityId>>;
    const auto first = shadow.actor_changes().size(); const auto before = shadow.snapshot();
    const InlineExecutor executor;
    auto result = shadow.create_force(request, [&](const NativeForceView&, EntityId frontier) { return builder(*before, frontier); }, executor);
    if (!result) return result;
    if (auto delivered = deliver_native_shadow_changes(shadow, first); !delivered) return Result::failure(delivered.error());
    if (auto continued = advance_native_segment(); !continued) return Result::failure(continued.error());
    return result;
}
core::Result<void> GalacticSession::stage_native_effect(
    NativeActionShadow& shadow, NativeEffectKind kind, std::vector<std::uint8_t> payload, NativeEffectPhase phase) {
    auto* state = native_barrier();
    if (!state || impl_->failed || impl_->native_replaying || kind < NativeEffectKind::fleet || kind > last_native_effect_kind
        || phase > NativeEffectPhase::world_service || payload.size() > galactic_replay_max_payload
        || impl_->native_dropped + impl_->native_effects.size() + state->journal_entries + impl_->executed_dropped + impl_->executed.size() + impl_->pending.size() >= galactic_max_commands
        || state->journal_entries >= std::numeric_limits<std::uint64_t>::max() - impl_->native_sequence) {
        impl_->failed = true;
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command, "native journal requires a live ordered owner and bounded payload"));
    }
    if (state->last_phase && phase < *state->last_phase) {
        impl_->failed = true;
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::command_order, "native journal phase rewound"));
    }
    const auto published = shadow.data_->publication;
    shadow.detach(); shadow.data_->record_request(NativeActionShadow::Data::JournalRequest{kind, std::move(payload), phase});
    shadow.data_->publication = published; // journaling never publishes private rows
    ++state->journal_entries; state->last_phase = phase;
    return core::Result<void>::success();
}
const GalacticSession::NativeInvasion* GalacticSession::native_shadow_invasion(const NativeActionShadow& shadow, std::uint64_t number) const noexcept {
    for (const NativeActionShadow::Data* layer = shadow.data_.get(); layer; layer = layer->read_parent.get())
        if (const auto at = layer->invasion_rows.find(number); at != layer->invasion_rows.end()) return at->second ? &*at->second : nullptr;
    const auto at = impl_->native_invasions.find(number);
    return at == impl_->native_invasions.end() ? nullptr : &at->second;
}
const GalacticSession::NativeInvasion* GalacticSession::native_shadow_pending_invasion(const NativeActionShadow& shadow) const noexcept {
    if (!impl_->native_invasion_queue.empty()) return native_shadow_invasion(shadow, impl_->native_invasion_queue.front());
    std::uint64_t first = std::numeric_limits<std::uint64_t>::max();
    for (const NativeActionShadow::Data* layer = shadow.data_.get(); layer; layer = layer->read_parent.get())
        if (!layer->new_invasion_queue.empty()) first = std::min(first, layer->new_invasion_queue.front());
    return first == std::numeric_limits<std::uint64_t>::max() ? nullptr : native_shadow_invasion(shadow, first);
}
core::Result<void> GalacticSession::stage_native_retire_invasion(NativeActionShadow& shadow, std::uint64_t number) {
    const auto* current = native_shadow_invasion(shadow, number);
    if (impl_->failed || !current) return invalid<void>("invasion reader release requires its retained identity");
    if (current->reader_released) return core::Result<void>::success();
    const auto published = shadow.snapshot(); auto request = *current; request.reader_released = true;
    shadow.detach();
    if (request.state == NativeInvasion::State::completed || request.state == NativeInvasion::State::unqueued) {
        shadow.data_->invasion_rows[number] = std::nullopt; --shadow.data_->invasion_records;
    } else shadow.data_->invasion_rows[number] = std::move(request);
    shadow.data_->publication = published;
    shadow.data_->record_request(NativeActionShadow::Data::InvasionRequest{true, 0, 0, {}, false, {}, number});
    std::vector<std::uint8_t> bytes; for (const auto word : std::array<std::uint64_t, 3>{1, 3, number}) detail::put_u64(bytes, word);
    if (auto saved = append_native_effect(NativeEffectKind::invasion, std::move(bytes)); !saved) return saved;
    return advance_native_segment();
}
core::Result<void> GalacticSession::retire_native_unadmitted_invasion(std::uint64_t number) {
    auto* shadow = native_shadow();
    if (impl_->failed || !shadow || !number || native_shadow_invasion(*shadow, number))
        return invalid<void>("an unadmitted invasion release requires a native action phase without the invasion's row");
    // No row changes and no native effect: nothing here exists to release. The ordered intent is what the lane's slice carries;
    // its world-side release (readmit_native_invasion_release) frees an admitted invasion or keeps a refused one as a refusal.
    const auto published = shadow->snapshot();
    shadow->detach();
    shadow->data_->publication = published;
    shadow->data_->record_request(NativeActionShadow::Data::InvasionRequest{true, 0, 0, {}, false, {}, number});
    return advance_native_segment();
}
core::Result<GalacticSession::NativeTransportLandingGate> GalacticSession::native_shadow_landing_available(
    const NativeActionShadow& shadow, PlayerId /* ownership safety belongs to the caller */, PlanetId planet, std::optional<std::uint32_t> hint) const {
    using Result = core::Result<NativeTransportLandingGate>;
    const auto snapshot = shadow.snapshot();
    if (!snapshot->control()) return invalid<NativeTransportLandingGate>("automatic landing surface owner unavailable");
    const auto* surface = session_detail::native_find_row(snapshot->control()->planets, planet, [](const auto& row) { return row.planet; });
    if (!surface) return invalid<NativeTransportLandingGate>("automatic landing surface identity unavailable");
    std::uint32_t count{};
    for (const auto& unit : surface->landed) if (unit.id) {
        const auto* actor = shadow.actor(unit.id); if (!actor || !actor->delete_pending) ++count;
    }
    assert(!hint || *hint == count); (void)hint;
    if (count >= snapshot->control()->max_ground_forces) return Result::success(NativeTransportLandingGate::capacity);
    if (!surface->surface_accessible) return Result::success(NativeTransportLandingGate::surface);
    // WGS-187: a mixed surface prefix does not refuse a later link.
    return Result::success(NativeTransportLandingGate::admitted);
}
void GalacticSession::set_script_conquest_handler(ScriptConquestHandler handler) {
    impl_->control_handler.script = std::move(handler);
}
void GalacticSession::consume_story_credit(PlayerId player) {
    impl_->credit_changes.credited.erase(player);
    impl_->credit_changes.cap_cuts.erase(player);
}
void GalacticSession::set_script_conquest_replay(ScriptConquestReplay replay, std::function<bool()> pending) {
    impl_->control_handler.replay = std::move(replay);
    impl_->control_handler.pending = std::move(pending);
}
bool GalacticSession::script_conquests_pending() const {
    return impl_->control_handler.pending && impl_->control_handler.pending();
}
core::Result<void> GalacticSession::deliver_script_conquests(std::optional<NativeAuthor> service) {
    const auto& callbacks = impl_->control_handler;
    if (!script_conquests_pending()) return core::Result<void>::success();
    return callbacks.replay(*this, service, callbacks.script);
}

core::Result<GalacticSession::NativeActionShadow> GalacticSession::begin_native_actions(std::size_t max_requests) const {
    if (const auto* current = native_shadow())
        return continue_native_actions(*current, max_requests, true, current->data_->tail);
    if (impl_->failed || !max_requests || max_requests > galactic_max_objects)
        return invalid<NativeActionShadow>("native shadow requires a live campaign and bounded requests");
    auto state = std::make_shared<NativeActionShadow::Data>();
    state->owner = impl_.get(); state->base = impl_->snapshot;
    state->destroys_other_forces = impl_->setup.ability_host && impl_->ability_consumption_handler;
    state->tells_script_conquests = bool(impl_->control_handler.script);
    state->system_hold = impl_->system_hold;
    for (const auto& seat : impl_->seats)
        if (seat.active && seat.kind == SeatKind::human && impl_->human_took_over(seat.player)) state->human_takeovers.push_back(seat.player);
    state->population_schema = impl_->native_population_schema; state->income_schema = impl_->native_income_schema;
    state->observer_generation = state->base->observer_input_generation();
    state->first_id = state->next_id = impl_->next_id;
    state->first_invasion = state->next_invasion = impl_->next_native_invasion; state->invasions_enabled = impl_->native_invasions_enabled;
    state->invasion_records = impl_->native_invasions.size(); state->invasion_transports = impl_->native_invasion_transport_count;
    state->live_objects = impl_->live_object_count; state->live_object_bound = impl_->live_object_bound; state->max_requests = max_requests;
    state->can_create = impl_->setup.census.has_value(); state->population_stale = impl_->population_stale;
    state->publication = state->base;
    if (impl_->production && state->base->production() && impl_->production->players != state->base->production()->players)
        state->production_projection = std::make_shared<const std::vector<ProductionPlayer>>(impl_->production->players);
    if (impl_->population != std::vector<PopulationTotal>(state->base->population().begin(), state->base->population().end()))
        state->population_projection = std::make_shared<const std::vector<PopulationTotal>>(impl_->population);
    if (state->base->movement()) state->movement = std::shared_ptr<const MovementSetup>(state->base, state->base->movement());
    if (state->base->victory()) state->victory = std::shared_ptr<const VictoryState>(state->base, &*state->base->victory());
    return core::Result<NativeActionShadow>::success(NativeActionShadow(std::move(state)));
}
core::Result<GalacticSession::NativeActionShadow> GalacticSession::begin_repeated_actions(const std::size_t max_requests,
    const std::uint64_t last, std::shared_ptr<const GalacticSnapshot> found) const {
    auto shadow = begin_native_actions(max_requests);
    if (!shadow || !found || native_shadow() || !repeats_recording() || impl_->repeated_rows_frontier != impl_->completed_tick) return shadow;
    const auto& changes = impl_->repeated_changes; // in the order of the entries
    const auto next = std::find_if(changes.begin(), changes.end(), [&](const auto& change) { return change.sequence > last; });
    if (next == changes.end()) return shadow; // no later entry: the world is as it was
    auto& state = *shadow.value().data_;
    state.base = state.publication = std::move(found);
    state.first_id = state.next_id = next->next_id; state.live_objects = next->live_objects;
    state.production_projection.reset(); state.population_projection.reset(); // of the finished step
    state.movement = state.base->movement() ? std::shared_ptr<const MovementSetup>(state.base, state.base->movement()) : nullptr;
    state.victory = state.base->victory() ? std::shared_ptr<const VictoryState>(state.base, &*state.base->victory()) : nullptr;
    return shadow;
}
namespace {
// Diagnostics only: the (source, target) pairs an income edge table holds; walked only while the profile is on.
std::size_t income_edge_rows(const session_detail::NativeIncomeEdges& edges) noexcept {
    if (!gc_profile::enabled.load(std::memory_order_relaxed)) return 0;
    std::size_t rows{};
    for (const auto& row : edges) rows += row.size();
    return rows;
}
}
core::Result<GalacticSession::NativeActionShadow> GalacticSession::begin_native_actions(
    PlayerId player, std::size_t max_requests) const {
    if (native_shadow()) return invalid<NativeActionShadow>("explicit native player roots require a completed world barrier");
    auto shadow = begin_native_actions(max_requests);
    if (!shadow) return shadow;
    if (!player || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(),
        [player](const auto& row) { return row.player_id == player; }))
        return invalid<NativeActionShadow>("native player layer requires a known player");
    shadow.value().data_->player = player;
    shadow.value().data_->fiscal_schema = impl_->native_fiscal_schema;
    if (impl_->setup.fiscal) {
        {
            const gc_profile::CopyScope copy_scope(gc_profile::Copy::shadow_base_income, impl_->setup.planets.size(), sizeof(math::Fixed));
            auto base_income = std::make_shared<std::vector<math::Fixed>>(); base_income->reserve(impl_->setup.planets.size());
            for (std::size_t i = 0; i < impl_->setup.planets.size(); ++i) base_income->push_back(impl_->planet_base_credits(i));
            shadow.value().data_->base_income = std::move(base_income);
        }
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::shadow_income_edges, income_edge_rows(impl_->income_edges),
            sizeof(std::pair<std::size_t, std::size_t>));
        shadow.value().data_->income_edges = std::make_shared<const session_detail::NativeIncomeEdges>(impl_->income_edges);
    }
    {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::shadow_graph, impl_->graph ? impl_->graph->nodes().size() : 0, sizeof(GraphNode));
        shadow.value().data_->graph = impl_->graph ? std::make_shared<const PlanetGraph>(*impl_->graph) : nullptr;
    }
    return shadow;
}
core::Result<GalacticSession> GalacticSession::create_lane_shell(const GalacticSession& live) {
    if (live.impl_->failed) return invalid<GalacticSession>("a lane shell requires a live campaign");
    return GalacticSession::create(live.impl_->setup);
}
core::Result<void> GalacticSession::refresh_lane(const GalacticSession& live) {
    if (live.native_shadow() || native_shadow() || live.impl_->failed || impl_->failed || &live == this
        || impl_->native_barrier_active.load(std::memory_order_acquire) || live.impl_->native_barrier_active.load(std::memory_order_acquire))
        return invalid<void>("a lane refresh requires two idle sessions");
    const auto& src = *live.impl_; auto& dst = *impl_;
    dst.snapshot = src.snapshot.current(); dst.completed_tick = src.completed_tick; dst.clock = src.clock;
    dst.next_id = src.next_id; dst.next_native_invasion = src.next_native_invasion;
    dst.native_invasions_enabled = src.native_invasions_enabled;
    {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::lane_refresh_invasions, src.native_invasions.size(), sizeof(src.native_invasions.begin()->second));
        dst.native_invasions = src.native_invasions;
    }
    dst.native_invasion_transport_count = src.native_invasion_transport_count;
    // Deliveries decided by the lane reach the same AI-owned sinks; world application later suppresses duplicate delivery.
    dst.native_actor_changes_handler = src.native_actor_changes_handler;
    dst.native_production_handler = src.native_production_handler;
    dst.native_production_outcome_handler = src.native_production_outcome_handler;
    dst.credit_notification_handler = src.credit_notification_handler;
    dst.native_movement_listener = src.native_movement_listener;
    dst.live_object_count = src.live_object_count; dst.system_hold = src.system_hold;
    {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::lane_refresh_population, src.population.size(), sizeof(PopulationTotal));
        dst.population = src.population; dst.population_stale = src.population_stale;
    }
    dst.population_pending_queue_projection = false;
    dst.native_population_schema = src.native_population_schema; dst.native_income_schema = src.native_income_schema;
    dst.native_fiscal_schema = src.native_fiscal_schema;
    {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::lane_refresh_income_edges, income_edge_rows(src.income_edges), sizeof(std::pair<std::size_t, std::size_t>));
        dst.income_edges = src.income_edges;
    }
    if (src.production && dst.production) {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::lane_refresh_production_players, src.production->players.size(), sizeof(src.production->players[0]));
        dst.production->players = src.production->players;
    }
    // #9101: shadow admission reads the seat table (admit_native_fleet checks the issuer's active seat before the shadow branch) and the
    // planet build entitlements an ability or corruption completion grants after the start (corruption_local_unlocks). The shell was
    // built from the setup, so both would otherwise be the tick-0 values for the whole game. Only these two are copied: everything else
    // shadow admission reads comes from the snapshot above or from the setup, which never changes.
    dst.seats = src.seats;
    if (src.ability_host && dst.ability_host) dst.ability_host->planet_entitlements = src.ability_host->planet_entitlements;
    dst.lane_base_credits.clear();
    if (src.setup.fiscal) {
        const gc_profile::CopyScope copy_scope(gc_profile::Copy::lane_refresh_base_credits, src.setup.planets.size(), sizeof(math::Fixed));
        dst.lane_base_credits.reserve(src.setup.planets.size());
        for (std::size_t i = 0; i < src.setup.planets.size(); ++i) dst.lane_base_credits.push_back(src.planet_base_credits(i));
    }
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::commit_native_actions(const NativeActionShadow& shadow, bool actor_changes_prepared, bool deliver_intents) {
    if (native_shadow()) return publish_native_batch(shadow, actor_changes_prepared, deliver_intents);
    if (!deliver_intents) return invalid<void>("manual native intent delivery requires an immediate player transaction");
    return commit_native_actions(std::span<const NativeActionShadow>(&shadow, 1), actor_changes_prepared);
}
core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::readmit_native_fleet(
    const NativeActionShadow::IntentRecord& intent) {
    if (!std::holds_alternative<NativeActionShadow::FleetRequest>(intent.request))
        return invalid<NativeFleetReceipt>("fleet reconciliation requires a fleet intent");
    auto result = readmit_native_movement(intent);
    if (!result) return core::Result<NativeFleetReceipt>::failure(result.error());
    return core::Result<NativeFleetReceipt>::success(result.value().event);
}
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::readmit_native_control(
    const NativeActionShadow::IntentRecord& intent) {
    if (!std::holds_alternative<NativeActionShadow::ControlRequest>(intent.request))
        return invalid<NativeTransportLandingReceipt>("control reconciliation requires a control intent");
    return readmit_native_movement(intent);
}
bool GalacticSession::native_lane_identity_in_use(EntityId first_id) const {
    if (impl_->fleets.contains(first_id) || impl_->actor_records.contains(first_id)) return true;
    if (impl_->production)
        for (const auto& planet : impl_->production->planets)
            for (const auto& queue : planet.queues)
                if (std::any_of(queue.begin(), queue.end(), [&](const auto& entry) { return entry.build_id == first_id; })) return true;
    return false;
}
core::Result<bool> GalacticSession::rewind_native_lane_identity(EntityId first_id, EntityId allocated) {
    if (!allocated || first_id >= impl_->next_id) return core::Result<bool>::success(false);
    // The lane range is empty until its slice is applied. An identity in use means the intent was consumed already:
    // no rewind, so the admission probe finds its identity span unmatched and the intent is refused (never an abort).
    if (native_lane_identity_in_use(first_id)) return core::Result<bool>::success(false);
    if (auto rewound = reserve_native_frontiers_rewindable(impl_->next_id, first_id, impl_->next_native_invasion, impl_->next_native_invasion); !rewound)
        return core::Result<bool>::failure(rewound.error());
    return core::Result<bool>::success(true);
}
core::Result<void> GalacticSession::restore_native_lane_identity() {
    if (!impl_->native_rewound_next) return core::Result<void>::success();
    return reserve_native_frontiers(impl_->next_id, impl_->native_rewound_next, impl_->next_native_invasion, impl_->next_native_invasion);
}
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::readmit_native_movement(
    const NativeActionShadow::IntentRecord& intent) {
    using Result = core::Result<NativeTransportLandingReceipt>;
    auto rewound = rewind_native_lane_identity(intent.first_id, intent.next_id >= intent.first_id ? intent.next_id - intent.first_id : 0);
    if (!rewound) return Result::failure(rewound.error());
    auto result = readmit_native_movement_unscoped(intent);
    if (rewound.value()) if (auto restored = restore_native_lane_identity(); !restored && result) return Result::failure(restored.error());
    return result;
}
// The admission probe shared by the ordered readmit (the candidate is then committed to the world) and the window overlay
// (the candidate is kept on a shadow chain): run the recorded request through the raw shadow admission and accept it only
// when the object and the identity span equal what the lane projected.
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::probe_native_movement(
    NativeActionShadow& candidate, const NativeActionShadow::IntentRecord& intent,
    const NativeFleetReceipt& projected, EntityId allocated) {
    using Result = core::Result<NativeTransportLandingReceipt>;
    const auto* request = std::get_if<NativeActionShadow::FleetRequest>(&intent.request);
    const auto* control = std::get_if<NativeActionShadow::ControlRequest>(&intent.request);
    const auto first = candidate.next_entity_id();
    auto checked = [&]() -> Result {
        if (request) {
            auto result = candidate.admit_fleet(request->player, request->payload, request->pending);
            if (!result) return Result::failure(result.error());
            return Result::success({result.value(), false});
        }
        using Kind = NativeActionShadow::ControlRequest::Kind;
        if (control->kind == Kind::actor_land)
            // A frozen surface count is not a live assertion after earlier players commit.
            return candidate.land_transport(control->player, control->object, control->target, control->pending);
        auto result = control->kind == Kind::launch
            ? candidate.launch_transport(control->player, control->object, control->target, control->pending)
            : candidate.land_transports(control->player, control->object, control->pending);
        if (!result) return Result::failure(result.error());
        return Result::success({result.value(), false});
    }();
    if (!checked) return checked;
    auto receipt = checked.value();
    if (receipt.event.admitted && (receipt.event.object != projected.object
        || candidate.next_entity_id() - first != allocated))
        receipt = {{false, 0, GalacticRejectReason::invalid_membership}, false};
    return Result::success(receipt);
}
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::readmit_native_movement_unscoped(
    const NativeActionShadow::IntentRecord& intent) {
    using Result = core::Result<NativeTransportLandingReceipt>;
    const auto* request = std::get_if<NativeActionShadow::FleetRequest>(&intent.request);
    const auto* control = std::get_if<NativeActionShadow::ControlRequest>(&intent.request);
    if (impl_->failed || native_shadow() || (!request && !control) || !intent.first_id || intent.next_id < intent.first_id
        || intent.next_id == std::numeric_limits<EntityId>::max()
        || intent.next_id - intent.first_id > galactic_max_objects || !intent.first_invasion
        || intent.first_invasion != intent.next_invasion
        || (intent.next_id != intent.first_id && (impl_->next_id > intent.first_id
            || intent.next_id == std::numeric_limits<EntityId>::max())))
        return invalid<NativeTransportLandingReceipt>("native movement reconciliation requires a valid ordered intent and the serial commit");
    const auto& projected = request ? request->receipt : control->receipt;
    const auto allocated = intent.next_id - intent.first_id;
    const auto burn = [&]() -> core::Result<void> {
        if (!allocated) return core::Result<void>::success();
        return reserve_native_identity_frontier(impl_->next_id, intent.next_id);
    };
    // A private refusal has already returned to its own chain. Preserve any
    // transient identities it consumed, but never retry that decision here.
    if (!projected.admitted) {
        if (auto reserved = burn(); !reserved) return Result::failure(reserved.error());
        return Result::success({projected, false});
    }
    auto opened = begin_native_actions(request ? request->player : control->player, galactic_max_objects);
    if (!opened) return Result::failure(opened.error());
    auto candidate = std::move(opened).value();
    // The admission probe owns only sparse rows. Listeners run once, after the
    // accepted candidate commits, never while checking a refused candidate.
    candidate.data_->movement_listener = {};
    if (allocated) candidate.data_->first_id = candidate.data_->next_id = intent.first_id;
    auto probed = probe_native_movement(candidate, intent, projected, allocated);
    if (!probed) return probed;
    auto receipt = probed.value();
    if (!receipt.event.admitted) {
        if (auto reserved = burn(); !reserved) return Result::failure(reserved.error());
        return Result::success(receipt);
    }
    if (allocated) if (auto reserved = reserve_native_identity_frontier(impl_->next_id, intent.first_id); !reserved)
        return Result::failure(reserved.error());
    if (auto committed = commit_native_actions(candidate); !committed) {
        impl_->failed = true; return Result::failure(committed.error());
    }
    return Result::success(receipt);
}
core::Result<GalacticSession::NativeActionShadow> GalacticSession::build_native_overlay(
    PlayerId opener, std::span<const NativeOverlayRecord> records, const PartitionExecutor& executor, NativeOverlayStats& stats) const {
    using Result = core::Result<NativeActionShadow>;
    using Shadow = NativeActionShadow;
    if (native_shadow() || impl_->failed) return invalid<NativeActionShadow>("a window overlay requires the completed world and no open native shadow");
    auto opened = begin_native_actions(opener, galactic_max_objects);
    if (!opened) return opened;
    auto root = std::move(opened).value();
    root.data_->free_players = true; root.data_->movement_listener = {}; root.data_->intent_sink = {};
    const auto clear_logs = [](NativeActionShadow& shadow) {
        shadow.data_->action_requests.clear(); shadow.data_->actor_changes.clear(); shadow.data_->script_usage_count = 0; shadow.data_->events.clear();
    };
    for (const auto& step : records) {
        if (!step.record) return invalid<NativeActionShadow>("a window overlay record is missing");
        const auto& intent = *step.record;
        ++stats.records;
        const auto allocated = intent.next_id >= intent.first_id ? intent.next_id - intent.first_id : 0;
        const auto fleet = std::get_if<Shadow::FleetRequest>(&intent.request);
        const auto control = std::get_if<Shadow::ControlRequest>(&intent.request);
        const auto force = std::get_if<Shadow::ForceRequest>(&intent.request);
        const auto production = std::get_if<Shadow::ProductionRequest>(&intent.request);
        const auto cash = std::get_if<Shadow::CashRequest>(&intent.request);
        const auto invasion = std::get_if<Shadow::InvasionRequest>(&intent.request);
        if (std::holds_alternative<Shadow::FinishRequest>(intent.request)) { ++stats.unreplayed_finish; continue; }
        if (std::holds_alternative<Shadow::JournalRequest>(intent.request)) { ++stats.unreplayed_journal; continue; }
        if (std::holds_alternative<Shadow::OrbitRecheckRequest>(intent.request)) { ++stats.unreplayed_orbit; continue; }
        if (invasion && invasion->retire) { ++stats.unreplayed_release; continue; }
        // One disposable continuation per record: kept only when admitted and the allocated span matches.
        auto next = continue_native_actions(root, galactic_max_objects, false, false);
        if (!next) return Result::failure(next.error());
        auto candidate = std::move(next).value();
        candidate.data_->movement_listener = {}; candidate.data_->intent_sink = {};
        // The shadow verbs refuse a player other than the chain's outside the prelude; the overlay chain serves every player in turn.
        // Tail work is tagged with the last selected player, so the request's own player decides (b21: caller 1 on a chain of player 3).
        candidate.data_->player = fleet ? fleet->player : control ? control->player : production ? production->request.player
            : cash ? cash->player : invasion ? invasion->player : step.player;
        if (intent.first_id) candidate.data_->first_id = candidate.data_->next_id = intent.first_id;
        if (intent.first_invasion) candidate.data_->first_invasion = candidate.data_->next_invasion = intent.first_invasion;
        bool admitted{};
        if (fleet || control) {
            const auto& projected = fleet ? fleet->receipt : control->receipt;
            if (projected.admitted) {
                auto probed = probe_native_movement(candidate, intent, projected, allocated);
                if (!probed) return Result::failure(probed.error());
                admitted = probed.value().event.admitted;
            }
        } else if (force) {
            if (!force->force) return invalid<NativeActionShadow>("a window overlay force record has no placement");
            const auto first = candidate.next_entity_id();
            auto made = candidate.create_force(force->force->request,
                [&](const NativeForceView&, EntityId) { return core::Result<NativeForcePlacement>::success(force->force->placement); }, executor);
            admitted = made && made.value() == force->actors && candidate.next_entity_id() - first == allocated;
        } else if (production) {
            if (production->receipt.admission == ProductionAdmission::allowed) {
                auto made = candidate.admit_production(production->request, executor,
                    [](const NativeProductionNotice&) { return core::Result<NativeProductionPayment>::success({}); },
                    impl_->corruption_local_unlocks(production->request.planet, production->request.player));
                if (!made) return Result::failure(made.error());
                admitted = made.value().admission == ProductionAdmission::allowed && made.value().build == production->receipt.build
                    && candidate.next_entity_id() == intent.next_id;
            }
        } else if (cash) {
            auto added = candidate.add_credits(cash->player, cash->delta, cash->multiplier);
            if (!added) return Result::failure(added.error());
            admitted = true;
        } else if (invasion) {
            if (invasion->receipt.admitted) {
                auto made = candidate.admit_invasion(invasion->player, invasion->fleet, invasion->transports, invasion->pending);
                if (!made) return Result::failure(made.error());
                admitted = made.value().admitted && made.value().request == invasion->receipt.request;
            }
        }
        if (!admitted) { ++stats.refused; continue; }
        ++stats.replayed;
        clear_logs(candidate);
        root = std::move(candidate);
    }
    clear_logs(root);
    root.data_->player = opener;
    return Result::success(std::move(root));
}
core::Result<GalacticSession::NativeInvasionReceipt> GalacticSession::readmit_native_invasion(
    const NativeActionShadow::IntentRecord& intent, bool reserved_lane) {
    using Result = core::Result<NativeInvasionReceipt>;
    const auto* request = std::get_if<NativeActionShadow::InvasionRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || request->retire || !intent.first_id || intent.first_id != intent.next_id
        || !intent.first_invasion || intent.next_invasion < intent.first_invasion
        || intent.next_invasion == std::numeric_limits<std::uint64_t>::max()
        || intent.next_invasion - intent.first_invasion > 1
        || (request->receipt.admitted && (intent.next_invasion != intent.first_invasion + 1
            || request->receipt.request != intent.first_invasion))
        || (!request->receipt.admitted && intent.next_invasion != intent.first_invasion))
        return invalid<NativeInvasionReceipt>("native invasion reconciliation requires its ordered admission intent");
    const bool rewind = reserved_lane && intent.next_invasion > intent.first_invasion
        && intent.first_invasion && intent.first_invasion < impl_->next_native_invasion;
    if (rewind) {
        if (impl_->native_invasions.contains(intent.first_invasion))
            return invalid<NativeInvasionReceipt>("native lane invasion identity is already in use");
        if (auto reserved = reserve_native_frontiers_rewindable(impl_->next_id, impl_->next_id,
            impl_->next_native_invasion, intent.first_invasion); !reserved) return Result::failure(reserved.error());
    }
    auto result = readmit_native_invasion_unscoped(intent);
    if (rewind) {
        auto restored = reserve_native_frontiers(impl_->next_id, impl_->next_id,
            impl_->next_native_invasion, impl_->native_rewound_invasion);
        if (!restored && result) return Result::failure(restored.error());
    }
    return result;
}
core::Result<GalacticSession::NativeInvasionReceipt> GalacticSession::readmit_native_invasion_unscoped(
    const NativeActionShadow::IntentRecord& intent) {
    using Result = core::Result<NativeInvasionReceipt>;
    const auto* request = std::get_if<NativeActionShadow::InvasionRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || request->retire || !intent.first_id
        || intent.first_id != intent.next_id || !intent.first_invasion
        || intent.next_invasion < intent.first_invasion
        || intent.next_invasion == std::numeric_limits<std::uint64_t>::max()
        || intent.next_invasion - intent.first_invasion > 1
        || (intent.next_invasion != intent.first_invasion && impl_->next_native_invasion > intent.first_invasion))
        return invalid<NativeInvasionReceipt>("native invasion reconciliation requires its ordered admission intent");
    const auto allocated = intent.next_invasion - intent.first_invasion;
    if ((request->receipt.admitted && (allocated != 1 || request->receipt.request != intent.first_invasion))
        || (!request->receipt.admitted && allocated))
        return invalid<NativeInvasionReceipt>("native invasion intent has inconsistent provisional identities");
    if (!request->receipt.admitted) return Result::success(request->receipt);
    auto opened = begin_native_actions(request->player, galactic_max_objects);
    if (!opened) return Result::failure(opened.error());
    auto candidate = std::move(opened).value();
    candidate.data_->first_invasion = candidate.data_->next_invasion = intent.first_invasion;
    auto checked = candidate.admit_invasion(request->player, request->fleet, request->transports, request->pending);
    if (!checked) return checked;
    if (!checked.value().admitted) {
        if (auto burned = reserve_native_frontiers(impl_->next_id, impl_->next_id,
            impl_->next_native_invasion, intent.next_invasion); !burned) return Result::failure(burned.error());
        return checked;
    }
    if (checked.value().request != request->receipt.request || candidate.next_native_invasion_id() != intent.next_invasion)
        return invalid<NativeInvasionReceipt>("canonical invasion candidate changed its reserved identity span");
    if (auto reserved = reserve_native_frontiers(impl_->next_id, impl_->next_id,
        impl_->next_native_invasion, intent.first_invasion); !reserved) return Result::failure(reserved.error());
    if (auto committed = commit_native_actions(candidate); !committed) {
        impl_->failed = true; return Result::failure(committed.error());
    }
    return checked;
}
core::Result<bool> GalacticSession::readmit_native_invasion_release(const NativeActionShadow::IntentRecord& intent) {
    const auto* request = std::get_if<NativeActionShadow::InvasionRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !request->retire || !request->number
        || !intent.first_id || intent.first_id != intent.next_id || !intent.first_invasion
        || intent.first_invasion != intent.next_invasion)
        return invalid<bool>("native invasion release requires its non-allocating ordered intent");
    // A speculative handle may have been refused, or an earlier owner already
    // released this reader. Neither case creates a replacement request.
    if (!native_invasion(request->number)) return core::Result<bool>::success(false);
    if (auto released = retire_native_invasion(request->number); !released) return core::Result<bool>::failure(released.error());
    return core::Result<bool>::success(true);
}
core::Result<math::Fixed> GalacticSession::readmit_native_cash(const NativeActionShadow::IntentRecord& intent) {
    const auto* request = std::get_if<NativeActionShadow::CashRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !intent.first_id || intent.first_id != intent.next_id
        || !intent.first_invasion || intent.first_invasion != intent.next_invasion)
        return invalid<math::Fixed>("native cash reconciliation requires its non-allocating ordered intent");
    // The canonical cap can change the actual windfall. Its notification runs
    // exactly once here, and its economic journal must use this returned delta.
    return add_credits(request->player, request->delta, request->multiplier);
}
core::Result<GalacticSession::NativeForceReceipt> GalacticSession::readmit_native_force(
    const NativeActionShadow::IntentRecord& intent, const NativeReconciledForceBuilder& builder, const PartitionExecutor& executor,
    const NativeCreationJournal& journal) {
    using Result = core::Result<NativeForceReceipt>;
    auto rewound = rewind_native_lane_identity(intent.first_id, intent.next_id >= intent.first_id ? intent.next_id - intent.first_id : 0);
    if (!rewound) return Result::failure(rewound.error());
    auto result = readmit_native_force_unscoped(intent, builder, executor);
    if (journal && result && result.value().admitted)
        if (auto written = journal(); !written) result = Result::failure(written.error());
    if (rewound.value()) if (auto restored = restore_native_lane_identity(); !restored && result) return Result::failure(restored.error());
    return result;
}
core::Result<GalacticSession::NativeForceReceipt> GalacticSession::readmit_native_force_unscoped(
    const NativeActionShadow::IntentRecord& intent, const NativeReconciledForceBuilder& builder, const PartitionExecutor& executor) {
    using Result = core::Result<NativeForceReceipt>;
    const auto* request = std::get_if<NativeActionShadow::ForceRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !request->force || !builder || !intent.first_id
        || intent.next_id < intent.first_id || intent.next_id == std::numeric_limits<EntityId>::max()
        || intent.next_id - intent.first_id > galactic_max_objects || !intent.first_invasion
        || intent.first_invasion != intent.next_invasion
        || (intent.next_id != intent.first_id && impl_->next_id > intent.first_id))
        return invalid<NativeForceReceipt>("native force reconciliation requires its ordered creation intent and qualified builder");
    const auto allocated = intent.next_id - intent.first_id;
    const auto refuse = [&]() -> Result {
        if (allocated) if (auto burned = reserve_native_identity_frontier(impl_->next_id, intent.next_id); !burned)
            return Result::failure(burned.error());
        return Result::success({false, {}});
    };
    if (impl_->live_object_count > galactic_max_objects - allocated) return refuse();
    auto opened = begin_native_actions(request->force->request.player, galactic_max_objects);
    if (!opened) return Result::failure(opened.error());
    auto candidate = std::move(opened).value();
    if (allocated) candidate.data_->first_id = candidate.data_->next_id = intent.first_id;
    const auto first = candidate.next_entity_id();
    bool ordinary_refusal{};
    std::optional<NativeForcePlacement> placement;
    auto checked = candidate.create_force(request->force->request, [&](const NativeForceView& view, EntityId frontier) {
        auto made = builder(view, frontier);
        if (!made) return core::Result<NativeForcePlacement>::failure(made.error());
        if (!made.value()) {
            ordinary_refusal = true;
            return invalid<NativeForcePlacement>("native force admission refused by its current placement owner");
        }
        const auto next = made.value()->next_id;
        if (next < frontier || next == std::numeric_limits<EntityId>::max() || next - frontier > galactic_max_objects)
            return invalid<NativeForcePlacement>("canonical force builder returned an invalid identity frontier");
        if (next - frontier != allocated) {
            ordinary_refusal = true;
            return invalid<NativeForcePlacement>("canonical force changed its reserved allocation shape");
        }
        placement = std::move(made).value();
        return core::Result<NativeForcePlacement>::success(*placement);
    }, executor);
    if (ordinary_refusal) return refuse();
    if (!checked) return Result::failure(checked.error());
    if (checked.value() != request->actors || candidate.next_entity_id() - first != allocated) return refuse();
    if (allocated) if (auto reserved = reserve_native_identity_frontier(impl_->next_id, intent.first_id); !reserved)
        return Result::failure(reserved.error());
    // Reuse the accepted immutable placement. Its builder and any actor/funding
    // callbacks run once, rather than repeating construction or random draws.
    auto actual = create_native_force(request->force->request, [&](const GalacticSnapshot&, EntityId) {
        return core::Result<NativeForcePlacement>::success(*placement);
    });
    if (!actual || actual.value() != checked.value()) {
        impl_->failed = true;
        if (!actual) return Result::failure(actual.error());
        return invalid<NativeForceReceipt>("canonical force disagrees with its admission probe");
    }
    return Result::success({true, std::move(actual).value()});
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::readmit_native_production(
    const NativeActionShadow::IntentRecord& intent, const PartitionExecutor& executor, const NativeProductionPreflight& preflight,
    const NativeCreationJournal& journal) {
    using Result = core::Result<NativeProductionReceipt>;
    auto rewound = rewind_native_lane_identity(intent.first_id, intent.next_id >= intent.first_id ? intent.next_id - intent.first_id : 0);
    if (!rewound) return Result::failure(rewound.error());
    auto result = readmit_native_production_unscoped(intent, executor, preflight);
    if (journal && result && result.value().admission == ProductionAdmission::allowed)
        if (auto written = journal(); !written) result = Result::failure(written.error());
    if (rewound.value()) if (auto restored = restore_native_lane_identity(); !restored && result) return Result::failure(restored.error());
    return result;
}
core::Result<GalacticSession::NativeProductionReceipt> GalacticSession::readmit_native_production_unscoped(
    const NativeActionShadow::IntentRecord& intent, const PartitionExecutor& executor, const NativeProductionPreflight& preflight) {
    using Result = core::Result<NativeProductionReceipt>;
    const auto* request = std::get_if<NativeActionShadow::ProductionRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !intent.first_id || intent.next_id < intent.first_id
        || intent.next_id == std::numeric_limits<EntityId>::max() || intent.next_id - intent.first_id > 1
        || !intent.first_invasion || intent.first_invasion != intent.next_invasion)
        return invalid<NativeProductionReceipt>("native production reconciliation requires its ordered admission intent");
    const bool projected = request->receipt.admission == ProductionAdmission::allowed;
    const auto allocated = intent.next_id - intent.first_id;
    if ((projected && (allocated != 1 || request->receipt.build != intent.first_id || impl_->next_id > intent.first_id))
        || (!projected && (allocated || request->receipt.build)))
        return invalid<NativeProductionReceipt>("native production intent has inconsistent provisional identities");
    if (!projected) return Result::success(request->receipt);
    auto opened = begin_native_actions(request->request.player, galactic_max_objects);
    if (!opened) return Result::failure(opened.error());
    auto candidate = std::move(opened).value();
    candidate.data_->first_id = candidate.data_->next_id = intent.first_id;
    // Reuse a queue-only read for this admission probe. The world itself stays
    // stale until its ordinary refresh, and unrelated shadows see no new read.
    if (candidate.data_->population_stale && impl_->production && candidate.data_->base->production()
        && impl_->population_pending_queue_projection && impl_->population_memo_enabled && !impl_->verify_cached_hash
        && impl_->population_projection_cache && (impl_->population_memo_ignore_pending_key
            || impl_->population_key() == impl_->population_projection_key)) {
        const auto& projection = *impl_->population_projection_cache;
        auto players = std::make_shared<std::vector<ProductionPlayer>>(impl_->production->players);
        auto resolved = projection.resolved_counts;
        static_cast<void>(session_detail::apply_native_population(*players, projection.totals, resolved));
        candidate.data_->production_projection = std::move(players);
        candidate.data_->population_projection = std::make_shared<const std::vector<PopulationTotal>>(projection.totals);
        candidate.data_->population_stale = false; candidate.data_->publication.reset();
    }
    // Pure admission checks current capacity, ownership and population. Its
    // mark callback has no side effects; actual funding runs once below.
    std::optional<NativeProductionNotice> notice;
    session_detail::NativeProductionAdmission probed;
    auto checked = candidate.admit_production(request->request, executor, [&](const NativeProductionNotice& input) {
        notice = input;
        return core::Result<NativeProductionPayment>::success({});
    }, impl_->corruption_local_unlocks(request->request.planet, request->request.player), &probed);
    if (!checked) return checked;
    if (checked.value().admission != ProductionAdmission::allowed) {
        if (auto burned = reserve_native_identity_frontier(impl_->next_id, intent.next_id); !burned)
            return Result::failure(burned.error());
        return checked;
    }
    if (checked.value().build != request->receipt.build || candidate.next_entity_id() != intent.next_id)
        return invalid<NativeProductionReceipt>("canonical production changed its reserved identity span");
    // The Foc owner checks its current goal/ledger without applying a mark.
    // Earlier goal removal is an ordinary refusal; malformed state is an error.
    if (preflight) {
        if (!notice) return invalid<NativeProductionReceipt>("canonical production probe omitted its mark notice");
        auto funded = preflight(*notice);
        if (!funded) return Result::failure(funded.error());
        if (!funded.value()) {
            if (auto burned = reserve_native_identity_frontier(impl_->next_id, intent.next_id); !burned)
                return Result::failure(burned.error());
            return Result::success({ProductionAdmission::credits, 0, checked.value().price});
        }
    }
    if (!impl_->native_production_handler) return invalid<NativeProductionReceipt>("canonical production requires its ledger owner");
    if (auto reserved = reserve_native_identity_frontier(impl_->next_id, intent.first_id); !reserved)
        return Result::failure(reserved.error());
    // The probe decided this admission on the very state the world holds now (same frontier, same census); the world commits that
    // decision instead of deciding it again (#9790). Verification mode decides again and refuses any difference.
    auto actual = commit_probed_native_production(request->request, executor, probed);
    if (!actual || actual.value().admission != ProductionAdmission::allowed || actual.value().build != checked.value().build
        || actual.value().price != checked.value().price) {
        impl_->failed = true;
        if (!actual) return actual;
        return invalid<NativeProductionReceipt>("canonical production disagrees with its admission probe");
    }
    return actual;
}
core::Result<bool> GalacticSession::readmit_native_finish(const NativeActionShadow::IntentRecord& intent) {
    const auto* request = std::get_if<NativeActionShadow::FinishRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !request->build || !intent.first_id
        || intent.first_id != intent.next_id || !intent.first_invasion || intent.first_invasion != intent.next_invasion)
        return invalid<bool>("native finish reconciliation requires its non-allocating ordered intent");
    if (!impl_->production || !impl_->economy) return invalid<bool>("native finish reconciliation requires production and accounts");
    bool present = false;
    for (const auto& planet : impl_->production->planets) for (const auto& queue : planet.queues)
        if (std::any_of(queue.begin(), queue.end(), [&](const auto& entry) { return entry.build_id == request->build; })) present = true;
    // A refused speculative build never had a canonical queue entry. Its
    // retained AI purchase owns failure/refund handling, without a fake finish.
    if (!present) return core::Result<bool>::success(false);
    // False too when it leaves the build alone now: a human who pays at the order took the planet's faction over since.
    return finish_native_production_task(request->build, request->salvage, request->multiplier);
}
core::Result<bool> GalacticSession::readmit_native_orbit_recheck(const NativeActionShadow::IntentRecord& intent) {
    const auto* request = std::get_if<NativeActionShadow::OrbitRecheckRequest>(&intent.request);
    if (impl_->failed || native_shadow() || !request || !request->player || !request->fleet || !intent.first_id
        || intent.first_id != intent.next_id || !intent.first_invasion || intent.first_invasion != intent.next_invasion)
        return invalid<bool>("native orbit reconciliation requires its non-allocating ordered intent");
    if (!impl_->movement_inputs) return invalid<bool>("native orbit reconciliation requires movement");
    const auto found = impl_->fleets.find(request->fleet);
    // Earlier canonical work may have consumed, moved or transferred this
    // frozen parent. Preserve that refusal and invoke no movement callbacks.
    if (found == impl_->fleets.end()) return core::Result<bool>::success(false);
    const auto& fleet = impl_->registry.get<session_detail::FleetData>(found->second);
    if (fleet.owner != request->player || !fleet.orbit || fleet.motion.transit)
        return core::Result<bool>::success(false);
    if (auto checked = recheck_native_orbit(request->player, request->fleet); !checked)
        return core::Result<bool>::failure(checked.error());
    return core::Result<bool>::success(true);
}
core::Result<void> GalacticSession::commit_native_actions(std::span<const NativeActionShadow> shadows,
    bool actor_changes_prepared, bool native_effects_prepared) {
    gc_profile::Scope profile_scope(gc_profile::Phase::layer_replay);
    if (shadows.empty()) return core::Result<void>::success();
    EntityId next_id = impl_->next_id;
    const NativeActionShadow::Data* previous{};
    for (const auto& shadow : shadows) {
        const auto& data = *shadow.data_;
        if (impl_->failed || data.owner != impl_.get() || data.base != impl_->snapshot.current() || data.first_id != next_id
            || data.parent.get() != previous || (previous && (data.player < previous->player
                || (data.player == previous->player && !data.continuation) || (previous->tail && !data.tail)
                || (!previous->prelude && data.prelude))) || (data.prelude && data.tail))
            return invalid<void>("native shadow chain is stale, unordered or belongs to another campaign");
        previous = &data; next_id = data.next_id;
    }
    const auto commit_credit_victory = [&](const NativeActionShadow::Data& data) {
        if (data.accounts.empty() || !data.victory) return;
        // The account check staged its result before live births, removals and return cancellations.
        // Only the live world has the resulting leader list, including changes from earlier layers.
        auto staged = *data.victory;
        staged.context.leaders = std::move(impl_->victory->context.leaders);
        impl_->victory = std::move(staged);
        impl_->dirty[static_cast<std::size_t>(StateSection::victory)] = true;
    };
    if (shadows.front().player()) {
        if (impl_->native_commit_publication) return invalid<void>("native barrier replay cannot nest publication batches");
        if (actor_changes_prepared && !impl_->pending_actor_changes.empty())
            return invalid<void>("prepared player layers require a settled actor notification frontier");
        struct RestoreHandlers {
            Impl& owner;
            NativeActorChangesHandler actors;
            const NativeActorChangesHandler* live_ability_actors;
            NativeMovementListener movement;
            CreditNotificationHandler credits;
            NativeProductionHandler production;
            NativeProductionOutcomeHandler outcomes;
            bool applying;
            std::shared_ptr<const GalacticSnapshot> failure_snapshot;
            bool committed{};
            ~RestoreHandlers() {
                owner.native_commit_publication.reset();
                if (!committed && failure_snapshot) owner.snapshot = std::move(failure_snapshot);
                owner.native_live_ability_actor_changes = live_ability_actors;
                owner.native_actor_changes_handler = std::move(actors); owner.native_movement_listener = std::move(movement);
                owner.credit_notification_handler = std::move(credits); owner.native_production_handler = std::move(production);
                owner.native_production_outcome_handler = std::move(outcomes);
                owner.native_applying = applying;
            }
        } restore{*impl_, impl_->native_actor_changes_handler, impl_->native_live_ability_actor_changes, impl_->native_movement_listener,
            impl_->credit_notification_handler, impl_->native_production_handler, impl_->native_production_outcome_handler, impl_->native_applying,
            native_effects_prepared ? impl_->snapshot.current() : nullptr};
        if (actor_changes_prepared) {
            impl_->native_live_ability_actor_changes = &restore.actors;
            impl_->native_actor_changes_handler = {};
        }
        if (native_effects_prepared) {
            impl_->native_commit_publications = 0;
            impl_->native_commit_publication = impl_->snapshot;
            impl_->native_applying = true; impl_->native_movement_listener = {}; impl_->credit_notification_handler = {}; impl_->native_production_outcome_handler = {};
        }
        const auto disagreed = [&]() {
            impl_->failed = true; return invalid<void>("native action layer disagrees with ordered commit");
        };
        for (const auto& shadow : shadows) {
            const auto& data = *shadow.data_;
            if (native_effects_prepared) impl_->native_commit_publication = data.view();
            if (data.immediate_batch) {
                const session_detail::NativeActorChangeCheckpoint pending_before(impl_->pending_actor_changes, actor_changes_prepared);
                std::vector<GalacticEvent> events(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
                const auto replay_from = impl_->pending_actor_changes.size();
                if (!data.forces.empty()) {
                    auto movement = std::make_shared<MovementSetup>(*impl_->movement_inputs);
                    for (const auto& force : data.forces) {
                        if (auto applied = apply_free_force(force->request, force->placement, *movement); !applied) return applied;
                        if (auto told = impl_->announce_native_force(force->request, force->placement, *movement); !told) return told;
                    }
                    impl_->movement_inputs = std::move(movement);
                }
                if (!actor_changes_prepared && impl_->native_actor_changes_handler)
                    keep_staged_ai_usage(impl_->pending_actor_changes, replay_from, data.actor_changes);
                pending_before.restore();
                for (const auto& [player, balance] : data.accounts) {
                    auto& accounts = impl_->economy->players;
                    const auto at = std::lower_bound(accounts.begin(), accounts.end(), player, [](const auto& row, auto id) { return row.player < id; });
                    at->credits = balance; impl_->dirty[static_cast<std::size_t>(StateSection::players)] = true;
                    impl_->credit_changes.credited.insert(player);
                    // The batch's movements are replayed below and bill their bribes themselves (WGM-84).
                    if (const auto paid = data.movement_paid.find(player); paid != data.movement_paid.end()) {
                        const auto unpaid = math::add(balance, paid->second);
                        if (!unpaid) return core::Result<void>::failure(unpaid.error());
                        at->credits = unpaid.value();
                    }
                }
                commit_credit_victory(data);
                events.insert(events.end(), data.events.begin(), data.events.end());
                impl_->snapshot = impl_->publish_native_snapshot(std::move(events));
                if (auto delivered = impl_->deliver_actor_changes(); !delivered) return delivered;
            }
            for (const auto& effect : data.action_requests) {
            auto applied = std::visit([&](const auto& request) -> core::Result<void> {
                using Request = std::remove_cvref_t<decltype(request)>;
                if constexpr (std::is_same_v<Request, NativeActionShadow::Data::CashRequest>) {
                    auto result = add_credits(request.player, request.delta, request.multiplier);
                    if (!result) return core::Result<void>::failure(result.error());
                    return result.value() == request.actual ? core::Result<void>::success() : disagreed();
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::ForceRequest>) {
                    auto result = create_native_force(request.force->request, [&](const GalacticSnapshot&, EntityId) {
                        return core::Result<NativeForcePlacement>::success(request.force->placement);
                    });
                    if (!result) return core::Result<void>::failure(result.error());
                    return result.value() == request.actors ? core::Result<void>::success() : disagreed();
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::ProductionRequest>) {
                    const auto handler = impl_->native_production_handler;
                    impl_->native_production_handler = [](const NativeProductionNotice&) {
                        return core::Result<NativeProductionPayment>::success({});
                    };
                    const InlineExecutor executor;
                    auto result = admit_native_production(request.request, executor);
                    impl_->native_production_handler = handler;
                    if (!result) return core::Result<void>::failure(result.error());
                    return result.value().admission == request.receipt.admission && result.value().build == request.receipt.build
                        && result.value().price == request.receipt.price ? core::Result<void>::success() : disagreed();
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::FinishRequest>) {
                    const auto finished = finish_native_production_task(request.build, request.salvage, request.multiplier);
                    return finished ? core::Result<void>::success() : core::Result<void>::failure(finished.error());
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::InvasionRequest>) {
                    if (request.retire) return retire_native_invasion(request.number);
                    auto result = admit_native_invasion(request.player, request.fleet, request.transports, request.pending);
                    if (!result) return core::Result<void>::failure(result.error());
                    return result.value() == request.receipt ? core::Result<void>::success() : disagreed();
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::JournalRequest>) {
                    const auto applying = impl_->native_applying; impl_->native_applying = false;
                    auto result = append_native_effect(request.kind, request.payload, request.phase);
                    impl_->native_applying = applying; return result;
                } else if constexpr (std::is_same_v<Request, NativeActionShadow::Data::OrbitRecheckRequest>) {
                    return recheck_native_orbit(request.player, request.fleet);
                } else {
                    auto result = [&]() -> core::Result<NativeFleetReceipt> {
                        if constexpr (std::is_same_v<Request, NativeActionShadow::Data::FleetRequest>)
                            return admit_native_fleet(request.player, request.payload, request.pending);
                        else {
                            using Kind = NativeActionShadow::Data::ControlRequest::Kind;
                            if (request.kind == Kind::launch) return launch_native_transport(request.player, request.object, request.target, request.pending);
                            if (request.kind == Kind::fleet_land) return land_native_transports(request.player, request.object, request.pending);
                            auto landed = land_native_transport(request.player, request.object, request.target, request.pending, request.live_landed);
                            if (!landed) return core::Result<NativeFleetReceipt>::failure(landed.error());
                            if (landed.value().linked != request.linked) {
                                impl_->failed = true; return invalid<NativeFleetReceipt>("native actor landing layer disagrees with ordered commit");
                            }
                            return core::Result<NativeFleetReceipt>::success(landed.value().event);
                        }
                    }();
                    if (!result) return core::Result<void>::failure(result.error());
                    return result.value().admitted == request.receipt.admitted && result.value().object == request.receipt.object
                        && result.value().reason == request.receipt.reason ? core::Result<void>::success() : disagreed();
                }
            }, effect.request);
            if (!applied) return applied;
        }
        }
        impl_->native_commit_publication.reset();
        if (native_effects_prepared && impl_->native_commit_publications) {
            const std::shared_ptr<const GalacticSnapshot> published = impl_->snapshot;
            bool unpublished_counts{};
            {
                struct RestoreCounts {
                    Impl& owner;
                    std::vector<ProductionPlayer> players;
                    std::vector<PopulationTotal> totals;
                    bool restore_players{}, restore_totals{};
                    ~RestoreCounts() {
                        if (restore_players) owner.production->players.swap(players);
                        if (restore_totals) owner.population.swap(totals);
                    }
                } counts{*impl_, {}, {}, false, false};
                // A final refused producer can refresh private counts without
                // publishing them. Preserve the last logical publication while
                // retaining the refreshed raw rows for the next native request.
                if (impl_->production && published->production()
                    && impl_->production->players != published->production()->players) {
                    counts.players = published->production()->players;
                    impl_->production->players.swap(counts.players); counts.restore_players = true;
                }
                if (!std::ranges::equal(impl_->population, published->population())) {
                    counts.totals.assign(published->population().begin(), published->population().end());
                    impl_->population.swap(counts.totals); counts.restore_totals = true;
                }
                unpublished_counts = counts.restore_players || counts.restore_totals;
                impl_->snapshot = impl_->make_snapshot({published->events().begin(), published->events().end()});
            }
            if (unpublished_counts) {
                // The new immutable snapshot contains the published counts;
                // subsequent raw refreshes must not share its generation key.
                auto generation = *impl_->economy_input_generation;
                ++generation.census; ++generation.accounts;
                impl_->economy_input_generation = std::make_shared<const EconomyInputGeneration>(std::move(generation));
            }
        }
        restore.committed = true;
        return core::Result<void>::success();
    }
    // World object scripts use an ordered first-class removal transaction. The
    // ordinary PR5 path below remains unchanged for batches without removals.
    // A removal batch is the only shape that carries ordered script steps; several shadows with removals are
    // refused outright (diagnostic, never an abort) instead of silently taking the ordinary path.
    // A story batch's lifts (WST-98) take the same ordered path: each launch follows the birth it lifts.
    const auto ordered = [](const NativeActionShadow& shadow) {
        return !shadow.data_->script_removed.empty() || !shadow.data_->script_launch_planets.empty() || shadow.data_->script_fleet_orders
            || !shadow.data_->script_owners.empty();
    };
    if (shadows.size() > 1 && std::any_of(shadows.begin(), shadows.end(), ordered))
        return invalid<void>("script removals require a single ordered shadow");
    if (shadows.size() == 1 && ordered(shadows.front())) {
        const auto& data = *shadows.front().data_;
        using Step = NativeActionShadow::Data::ScriptStep;
        // Every failure that can touch the world is refused in this validation pass, before the first mutation: the
        // journal limits, the removal family, the cash arithmetic, and the one result apply_native_force reads from
        // constructed state (each placed fleet's combat-skip facts, predicted over the batch's own earlier births and
        // removals). The apply loop below therefore has no world-mutation failure left. remove_actors' own sortedness,
        // duplicate and id guards cannot fire: the family is a sorted set of live ids. The only error that can still
        // come back after the commit is the ordinary Lua handler delivery error of deliver_actor_changes(), exactly as on
        // the non-removal path. The guard below only restores the batch-owned rows should a later change add a failure
        // that this pass does not know about.
        if (impl_->failed || impl_->native_replaying)
            return invalid<void>("script batch requires a live ordered owner");
        std::size_t journal_steps = data.script_captures.size();
        std::optional<NativeEffectPhase> last_phase;
        std::uint64_t last_frontier = impl_->completed_tick;
        bool have_last = false;
        if (!impl_->native_effects.empty()) {
            have_last = true; last_frontier = impl_->native_effects.back().frontier;
            last_phase = impl_->native_effects.back().phase;
        }
        if (have_last && (impl_->completed_tick < last_frontier
                || (impl_->completed_tick == last_frontier && NativeEffectPhase::barrier < *last_phase)))
            return invalid<void>("script batch journal phase would rewind");
        for (const auto& step : data.script_steps) {
            if (step.kind == Step::Kind::journal) {
                if (step.effect < NativeEffectKind::fleet || step.effect > last_native_effect_kind
                    || step.payload.size() > galactic_replay_max_payload)
                    return invalid<void>("script batch journal entry is out of range");
                ++journal_steps;
            } else if (step.kind == Step::Kind::despawn || step.kind == Step::Kind::launch || step.kind == Step::Kind::fleet) {
                ++journal_steps;
            } else if (step.kind == Step::Kind::owner) {
                journal_steps += 2;
            }
        }
        const auto journal_used = impl_->native_dropped + impl_->native_effects.size() + impl_->executed_dropped
            + impl_->executed.size() + impl_->pending.size();
        if (journal_used > impl_->journal_bound || impl_->journal_bound - journal_used < journal_steps
            || impl_->native_sequence > std::numeric_limits<std::uint64_t>::max() - journal_steps)
            return invalid<void>("script batch exceeds the galactic command journal");
        struct ScriptRestore {
            Impl& owner;
            std::shared_ptr<const GalacticSnapshot> snapshot;
            std::optional<PlayerEconomySetup> economy;
            std::shared_ptr<const MovementSetup> movement;
            std::optional<VictoryState> victory;
            decltype(Impl::dirty) dirty;
            std::size_t journal_size;
            std::uint64_t sequence;
            bool committed{};
            ~ScriptRestore() {
                if (committed) return;
                owner.snapshot = std::move(snapshot); owner.economy = std::move(economy);
                owner.movement_inputs = std::move(movement); owner.victory = std::move(victory);
                owner.dirty = dirty;
                if (owner.native_effects.size() > journal_size) owner.native_effects.resize(journal_size);
                owner.native_sequence = sequence;
                owner.drop_native_authors(sequence);
            }
        } script_restore{*impl_, impl_->snapshot, impl_->economy, impl_->movement_inputs, impl_->victory, impl_->dirty,
            impl_->native_effects.size(), impl_->native_sequence};
        const session_detail::NativeActorChangeCheckpoint script_pending(impl_->pending_actor_changes, true);
        struct PendingRestore {
            const session_detail::NativeActorChangeCheckpoint& pending; const bool& committed;
            ~PendingRestore() { if (!committed) pending.restore(); }
        } pending_restore{script_pending, script_restore.committed};
        std::set<EntityId> live;
        std::map<EntityId, EntityId> parents;
        std::map<PlayerId, math::Fixed> balances;
        // Overlay over the live actor rows and payload tables for the combat-skip prediction: the births of earlier
        // force steps (with the type facts record_actor fills in) and the families of earlier removal steps.
        std::map<EntityId, CensusObject> born_actors;
        std::map<EntityId, const MovementContents*> born_contents;
        std::set<EntityId> removed_actors;
        const auto predicted_actor = [&](EntityId id) -> const CensusObject* {
            if (removed_actors.contains(id)) return nullptr;
            if (const auto born = born_actors.find(id); born != born_actors.end()) return &born->second;
            const auto at = impl_->actor_records.find(id);
            return at == impl_->actor_records.end() ? nullptr : &at->second;
        };
        const auto predicted_contents = [&](EntityId id) -> const MovementContents* {
            if (removed_actors.contains(id)) return nullptr;
            if (const auto born = born_contents.find(id); born != born_contents.end()) return born->second;
            const auto& rows = impl_->movement_inputs->contents;
            const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, auto key) { return row.container < key; });
            return at != rows.end() && at->container == id ? &*at : nullptr;
        };
        // The exact call apply_native_force makes after it constructed the force, over only the rows it reads.
        const auto predict_fleet_skips = [&](const NativeForcePlacement& placement) -> core::Result<void> {
            if (!impl_->production || !impl_->production->fleet_blockers) return core::Result<void>::success();
            for (const auto& fleet : placement.fleets) {
                std::vector<CensusObject> records;
                MovementSetup payload;
                std::set<EntityId> visited;
                std::vector<EntityId> pending{fleet.id};
                for (const auto& member : fleet.members) pending.push_back(member.id);
                while (!pending.empty()) {
                    const auto id = pending.back(); pending.pop_back();
                    if (!visited.insert(id).second) continue;
                    if (const auto* actor = predicted_actor(id)) records.push_back(*actor);
                    if (const auto* row = predicted_contents(id)) {
                        auto copy = *row;
                        std::erase_if(copy.children, [&](const auto& child) { return removed_actors.contains(child.id); });
                        for (const auto& child : copy.children) pending.push_back(child.id);
                        payload.contents.push_back(std::move(copy));
                    }
                }
                std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
                std::sort(payload.contents.begin(), payload.contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
                if (auto skip = fleet_combat_skip(fleet, records, &payload); !skip) return core::Result<void>::failure(skip.error());
            }
            return core::Result<void>::success();
        };
        if (impl_->economy) for (const auto& account : impl_->economy->players) balances.emplace(account.player, account.credits);
        for (const auto& actor : impl_->snapshot->actor_records()) { live.insert(actor.id); parents.emplace(actor.id, actor.container); }
        for (const auto& step : data.script_steps) {
            if (step.kind == Step::Kind::force) {
                if (step.force >= data.forces.size()) return invalid<void>("script batch force index is invalid");
                if (!impl_->movement_inputs) return invalid<void>("script batch creation requires movement state");
                const auto& placement = data.forces[step.force]->placement;
                if (placement.clear_space_structures && impl_->production) {
                    // CGS-10: what this creation removes is not live for a later removal of the batch.
                    const auto planet = data.forces[step.force]->request.planet;
                    const auto drop = [&](const std::vector<ProductionObject>& objects) {
                        for (const auto& object : objects)
                            if (object.kind == ProductionKind::structure && object.domain == ProductionDomain::space) {
                                live.erase(object.id); removed_actors.insert(object.id);
                            }
                    };
                    for (const auto& row : impl_->production->planets) if (row.planet == planet) drop(row.objects);
                    for (const auto& earlier : data.script_steps) {
                        if (&earlier == &step) break;
                        if (earlier.kind == Step::Kind::force && data.forces[earlier.force]->request.planet == planet)
                            drop(data.forces[earlier.force]->placement.structures);
                    }
                }
                for (const auto& actor : placement.originals) {
                    live.insert(actor.id); parents.emplace(actor.id, actor.container);
                }
                // The births land before the skip is read, so the overlay takes them first.
                for (const auto& actor : placement.originals) {
                    auto row = actor;
                    if (row.combat_role == ActorCombatRole::unavailable && impl_->production && impl_->production->nested_creation) {
                        const auto& types = impl_->production->nested_creation->types;
                        const auto fact = std::lower_bound(types.begin(), types.end(), row.current_type,
                            [](const auto& value, auto key) { return value.type < key; });
                        if (fact != types.end() && fact->type == row.current_type && fact->combat_role != ActorCombatRole::unavailable) {
                            row.combat_role = fact->combat_role; row.abilities = fact->abilities; row.garrison = false;
                        }
                    }
                    removed_actors.erase(row.id);
                    born_actors.insert_or_assign(row.id, std::move(row));
                }
                for (const auto& row : placement.contents) born_contents.insert_or_assign(row.container, &row);
                if (auto predicted = predict_fleet_skips(placement); !predicted) return predicted;
            } else if (step.kind == Step::Kind::cash) {
                const auto account = balances.find(step.player);
                if (account == balances.end()) return invalid<void>("script batch account disappeared");
                auto balance = math::add(account->second, step.actual);
                if (!balance) return core::Result<void>::failure(balance.error());
                account->second = balance.value();
            } else if (step.kind == Step::Kind::launch || step.kind == Step::Kind::fleet || step.kind == Step::Kind::owner) {
                continue;
            } else if (step.kind == Step::Kind::despawn && !live.erase(step.actor)) {
                return invalid<void>("script batch removal is not live at publication");
            } else if (step.kind == Step::Kind::despawn) {
                std::set<EntityId> family{step.actor};
                bool changed = true;
                while (changed) {
                    changed = false;
                    for (const auto& [child, parent] : parents)
                        if (parent != child && family.contains(parent)) changed |= family.insert(child).second;
                }
                // #8552: the emptied company transports above it leave too (the rule of script_removal_family).
                session_detail::add_emptied_company_transports(family,
                    impl_->production && impl_->production->nested_creation ? &*impl_->production->nested_creation : nullptr,
                    [&](EntityId actor) -> const CensusObject* { return parents.contains(actor) ? predicted_actor(actor) : nullptr; },
                    [&](EntityId parent, auto&& visit) {
                        for (const auto& row : parents)
                            if (row.second == parent && row.first != parent)
                                if (const auto* child = predicted_actor(row.first)) visit(*child);
                    });
                if (family.size() > galactic_max_objects) return invalid<void>("script batch removal family is too large");
                for (const auto id : family) {
                    if (impl_->planets.contains(id) || impl_->routes.contains(id))
                        return invalid<void>("script batch removal reaches a planet or route");
                    live.erase(id);
                    removed_actors.insert(id);
                }
            }
        }
        const auto replay_from = impl_->pending_actor_changes.size();
        auto movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
        std::vector<GalacticEvent> owner_events;
        const bool tell_transfers = shadows.front().has_script_conquests();
        math::Fixed cash_paid{};
        for (const auto& step : data.script_steps) {
            if (step.kind == Step::Kind::force) {
                const auto& force = *data.forces[step.force];
                if (!movement) return invalid<void>("script batch creation requires movement state");
                if (auto applied = apply_free_force(force.request, force.placement, *movement); !applied) return applied;
                if (auto told = impl_->announce_native_force(force.request, force.placement, *movement); !told) return told;
                impl_->movement_inputs = movement;
            } else if (step.kind == Step::Kind::cash && tell_transfers) {
                // Earlier captures can change both the account and its cap since staging.
                auto paid = add_credits(step.player, step.delta, step.factor);
                if (!paid) { impl_->failed = true; return core::Result<void>::failure(paid.error()); }
                cash_paid = paid.value();
            } else if (step.kind == Step::Kind::cash) {
                auto& accounts = impl_->economy->players;
                const auto at = std::lower_bound(accounts.begin(), accounts.end(), step.player, [](const auto& row, auto key) { return row.player < key; });
                if (at == accounts.end() || at->player != step.player) return invalid<void>("script batch account disappeared");
                auto balance = math::add(at->credits, step.actual);
                if (!balance) return core::Result<void>::failure(balance.error());
                at->credits = balance.value(); impl_->dirty[static_cast<std::size_t>(StateSection::players)] = true;
                impl_->credit_changes.credited.insert(step.player); // WGEP-126: also when the cap swallowed it
                // With an owner change in the step the staged victory is older than the world's: test the account here,
                // as add_credits does on replay.
                if (!data.script_owners.empty())
                    if (auto tested = impl_->test_credit_condition(step.player, impl_->completed_tick, owner_events); !tested) {
                        impl_->failed = true; return tested;
                    }
            } else if (step.kind == Step::Kind::journal) {
                auto payload = tell_transfers && step.cash_receipt ? step.cash_receipt(cash_paid) : step.payload;
                if (auto saved = append_native_effect(step.effect, std::move(payload)); !saved) return saved;
            } else if (step.kind == Step::Kind::owner && tell_transfers) {
                // A listener can have changed the next site. Never send away the wrong forces.
                const auto previous = static_cast<PlayerId>(step.target);
                const auto current = snapshot();
                const auto planet = std::ranges::find(current->planets(), step.actor, &Planet::id);
                if (planet == current->planets().end() || planet->owner != previous) {
                    impl_->failed = true;
                    return invalid<void>("script planet owner changed after admission");
                }
                // From the first loss onwards listeners can have seen the prefix. A failed
                // publication is terminal and must not restore just the batch's accounts.
                script_restore.committed = true;
                impl_->hold_script_delivery = true;
                auto left = send_planet_forces_away(step.actor, previous, step.player);
                impl_->hold_script_delivery = false;
                if (!left || !left.value()) {
                    impl_->failed = true;
                    return left ? invalid<void>("script departure lost its planet") : core::Result<void>::failure(left.error());
                }
                if (auto saved = append_native_effect(step.effect, step.departure); !saved) return saved;
                const auto first = impl_->control_effects.size();
                auto changed = set_planet_site_owner(step.actor, step.player);
                if (!changed || !changed.value() || first == impl_->control_effects.size() || !impl_->control_effects.back().owner_changed) {
                    impl_->failed = true;
                    return changed ? invalid<void>("script transfer did not change owner") : core::Result<void>::failure(changed.error());
                }
                ScriptConquest conquest{impl_->control_effects.back()};
                impl_->control_effects.pop_back(); // the resident script owns this telling
                auto site = step.payload;
                site.push_back(script_conquest_marker);
                if (auto saved = append_native_effect(step.effect, std::move(site)); !saved) return saved;
                record_story_capture(conquest.effect);
                impl_->refresh_snapshot();
                if (auto told = impl_->control_handler.script(conquest, false); !told) {
                    impl_->failed = true; return told;
                }
                movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
            } else if (step.kind == Step::Kind::owner) {
                // WST-42: the control routine changes many owners' rows; a failure past here cannot be rolled back.
                const auto& rows = impl_->control->planets;
                const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == step.actor; });
                if (at == rows.end()) { impl_->failed = true; return invalid<void>("script batch planet disappeared"); }
                if (auto changed = impl_->story_planet_faction(step.actor, step.player, impl_->completed_tick, owner_events, false); !changed) {
                    impl_->failed = true; return changed;
                }
                if (auto saved = append_native_effect(step.effect, step.payload); !saved) return saved;
                impl_->refresh_snapshot();
                impl_->hold_script_delivery = true; // destroyed forces reach the AI with the batch's other changes
                auto left = impl_->depart_planet_forces(step.actor, static_cast<std::size_t>(at - rows.begin()),
                    static_cast<PlayerId>(step.target), owner_events);
                impl_->hold_script_delivery = false;
                if (!left) { impl_->failed = true; return left; }
                if (auto saved = append_native_effect(step.effect, step.departure); !saved) return saved;
                movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
            } else if (step.kind == Step::Kind::launch) {
                // The world's launch writes its own journal entry; its actor changes reach the AI with the batch's below.
                impl_->hold_script_delivery = true;
                auto launched = launch_native_transport(step.player, step.actor, step.target, false);
                impl_->hold_script_delivery = false;
                if (!launched) return core::Result<void>::failure(launched.error());
                if (launched.value().admitted != step.receipt.admitted || launched.value().object != step.receipt.object
                    || launched.value().reason != step.receipt.reason) {
                    impl_->failed = true; return invalid<void>("native action layer disagrees with ordered commit");
                }
                movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
            } else if (step.kind == Step::Kind::fleet) {
                // The world's fleet admission writes its own journal entry; its actor changes reach the AI with the batch's below.
                impl_->hold_script_delivery = true;
                auto admitted = admit_native_fleet(step.player, step.command, false);
                impl_->hold_script_delivery = false;
                if (!admitted) return core::Result<void>::failure(admitted.error());
                if (admitted.value().admitted != step.receipt.admitted || admitted.value().object != step.receipt.object
                    || admitted.value().reason != step.receipt.reason) {
                    impl_->failed = true; return invalid<void>("native action layer disagrees with ordered commit");
                }
                movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
            } else {
                std::vector<std::uint8_t> payload; detail::put_u64(payload, step.actor);
                payload.push_back(1); // #8552: written under the emptied-transport rule (see despawn_script_object)
                if (auto saved = append_native_effect(NativeEffectKind::object_despawn, std::move(payload)); !saved) return saved;
                const auto family = script_removal_family(step.actor, true);
                if (auto removed = remove_actors(family, {}, false, false); !removed) return removed;
                // A removal may replace the world's movement publication.
                movement = impl_->movement_inputs ? std::make_shared<MovementSetup>(*impl_->movement_inputs) : nullptr;
            }
            impl_->refresh_snapshot();
        }
        if (data.script_owners.empty()) commit_credit_victory(data);
        std::vector<GalacticEvent> events(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
        for (const auto& event : data.events)
            if (data.script_owners.empty() || event.kind != GalacticEventKind::victory_pending) events.push_back(event);
        events.insert(events.end(), owner_events.begin(), owner_events.end());
        impl_->snapshot = impl_->make_snapshot(std::move(events));
        if (!actor_changes_prepared && impl_->native_actor_changes_handler) {
            std::vector<NativeActorChange> surviving;
            for (const auto& change : data.actor_changes)
                if (!shadows.front().script_removed(change.actor)) surviving.push_back(change);
            keep_staged_ai_usage(impl_->pending_actor_changes, replay_from, surviving);
        }
        script_restore.committed = true;
        return actor_changes_prepared ? core::Result<void>::success() : impl_->deliver_actor_changes();
    }
    // Validation/placement and notification staging are already complete.
    // This ordered commit applies only new output entities, never a scene copy.
    const session_detail::NativeActorChangeCheckpoint pending_before(impl_->pending_actor_changes, actor_changes_prepared);
    std::vector<GalacticEvent> events(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
    for (const auto& shadow : shadows) {
        const auto& data = *shadow.data_;
        const auto replay_from = impl_->pending_actor_changes.size();
        if (!data.forces.empty()) {
            auto movement = std::make_shared<MovementSetup>(*impl_->movement_inputs);
            for (const auto& force : data.forces) {
                if (auto applied = apply_free_force(force->request, force->placement, *movement); !applied) return applied;
                if (auto told = impl_->announce_native_force(force->request, force->placement, *movement); !told) return told;
            }
            impl_->movement_inputs = std::move(movement);
        }
        if (!actor_changes_prepared && impl_->native_actor_changes_handler)
            keep_staged_ai_usage(impl_->pending_actor_changes, replay_from, data.actor_changes);
        pending_before.restore();
        for (const auto& [id, balance] : data.accounts) {
            auto& accounts = impl_->economy->players;
            const auto at = std::lower_bound(accounts.begin(), accounts.end(), id, [](const auto& row, auto key) { return row.player < key; });
            at->credits = balance; impl_->credit_changes.credited.insert(id);
            impl_->dirty[static_cast<std::size_t>(StateSection::players)] = true;
        }
        commit_credit_victory(data);
        events.insert(events.end(), data.events.begin(), data.events.end());
    }
    impl_->snapshot = impl_->make_snapshot(std::move(events));
    return impl_->deliver_actor_changes();
}

core::Result<GalacticSession::DueHeroPlacement> GalacticSession::place_due_hero(
    const NativeProductionRequest& request, const NativeForceBuilder& builder, const PartitionExecutor& executor, bool* refused) {
    using Result = core::Result<DueHeroPlacement>;
    auto& impl = *impl_;
    if (refused) *refused = false;
    if (impl.failed || !builder || !impl.production || !impl.production->nested_creation || !impl.control
        || !impl.movement_inputs || !impl.setup.census)
        return invalid<DueHeroPlacement>("due placement requires qualified live production services");
    const auto site = std::find_if(impl.production->planets.begin(), impl.production->planets.end(),
        [&](const auto& row) { return row.planet == request.planet; });
    if (!request.type || !impl.planets.contains(request.planet) || site == impl.production->planets.end()
        || std::none_of(impl.setup.players.begin(), impl.setup.players.end(), [&](const auto& p) { return p.player_id == request.player; }))
        return Result::success({}); // WGM-132: an invalid placement destination has no primary.
    if (refused) *refused = true; // until the commit below, a failure is a refusal of this placement
    auto staged = builder(*impl.snapshot, impl.next_id);
    if (!staged) return Result::failure(staged.error());
    auto& placement = staged.value();
    auto validated = validate_native_force(request, placement, impl.next_id, impl.live_object_count,
        *impl.production->nested_creation, [&](EntityId id) { return bool(impl.snapshot->current_type(id)); }, impl.live_object_bound);
    if (!validated) return Result::failure(validated.error());
    const auto primary = [&](const auto& row) { return row.id == placement.primary; };
    if (placement.primary && std::none_of(placement.originals.begin(), placement.originals.end(), primary)
        && std::none_of(placement.cleared_structures.begin(), placement.cleared_structures.end(), primary))
        return invalid<DueHeroPlacement>("due placement primary must belong to its committed object tree");
    if (refused) *refused = false;
    auto movement = std::make_shared<MovementSetup>(*impl.movement_inputs);
    note_native_output_published(); // due-hero reward writes live owners
    if (auto applied = impl.apply_native_force(request, placement, *movement); !applied)
        return Result::failure(applied.error());
    if (auto told = impl.announce_native_force(request, placement, *movement); !told) return Result::failure(told.error());
    impl.movement_inputs = std::move(movement);
    // The next due record reads the newly committed census through the same partition executor.
    if (auto refreshed = impl.refresh_population(executor); !refreshed) return Result::failure(refreshed.error());
    const auto old = impl.snapshot->events();
    impl.snapshot = impl.make_snapshot({old.begin(), old.end()}, &executor);
    if (auto delivered = impl.deliver_actor_changes(); !delivered) return Result::failure(delivered.error());
    return Result::success({placement.primary, placement.originals});
}

core::Result<HeroStructureState> GalacticSession::due_hero_structure_state(
    const HeroReturnRecord& record, const PartitionExecutor& executor) {
    auto& impl = *impl_;
    if (!impl.production || !impl.setup.census)
        return invalid<HeroStructureState>("due hero revalidation requires the live original census");
    if (auto refreshed = impl.refresh_population(executor); !refreshed)
        return core::Result<HeroStructureState>::failure(refreshed.error());
    HeroStructureState state;
    const auto owner = impl.original_owned_counts.find(record.owner);
    if (owner == impl.original_owned_counts.end()) return core::Result<HeroStructureState>::success(state);
    if (const auto row = owner->second.find(record.type); row != owner->second.end()) state.owned_instances = row->second;
    if (const auto row = owner->second.find(record.structure); row != owner->second.end()) state.owned_structures = row->second;
    for (const auto& planet : impl.production->planets) {
        if (!impl.planets.contains(planet.planet)
            || impl.registry.get<session_detail::PlanetData>(impl.planets.at(planet.planet)).owner != record.owner) continue;
        if ((planet.starbase_owner == record.owner && planet.starbase_type == record.structure)
            || std::any_of(planet.objects.begin(), planet.objects.end(), [&](const auto& row) {
                return row.type == record.structure && row.owner == record.owner;
            })) state.planets.push_back(planet.planet);
    }
    return core::Result<HeroStructureState>::success(std::move(state));
}
} // namespace eawr::sim::galactic
