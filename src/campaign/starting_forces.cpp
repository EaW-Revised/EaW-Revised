#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/load_notes.hpp"
#include "eawr/core/text.hpp"

#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/movement.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <string_view>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;
template<class T> core::Result<T> refuse(const std::string& message) {
    core::Diagnostic error; error.code = std::string(gc::diagnostic_codes::invalid_setup);
    error.message = "WGS-80 starting placement: " + message;
    return core::Result<T>::failure(std::move(error));
}
const units::GalacticType* original(const StartingForceInputs& inputs, gc::TypeId id) {
    const auto at = std::lower_bound(inputs.bindings.begin(), inputs.bindings.end(), id,
        [](const auto& row, gc::TypeId wanted) { return row.id < wanted; }); // bindings are ordered by identity
    return at == inputs.bindings.end() || at->id != id ? nullptr : inputs.types.find(at->original_type);
}
gc::TypeId identity(const StartingForceInputs& inputs, std::string_view name) {
    const auto* wanted = inputs.types.find(name);
    if (!wanted) return 0;
    const auto at = std::find_if(inputs.bindings.begin(), inputs.bindings.end(),
        [&](const auto& row) { return inputs.types.find(row.original_type) == wanted; });
    return at == inputs.bindings.end() ? 0 : at->id;
}
const StartingForceRuntimeType* runtime(const StartingForceInputs& inputs, gc::TypeId id) {
    const auto at = std::find_if(inputs.runtime_types.begin(), inputs.runtime_types.end(),
        [&](const auto& row) { return row.type == id; });
    return at == inputs.runtime_types.end() ? nullptr : &*at;
}
bool behaves(const units::GalacticType& type, std::string_view name) {
    return std::find(type.behavior.begin(), type.behavior.end(), name) != type.behavior.end();
}
gc::ActorCombatRole combat_role(const units::GalacticType& type) {
    if (behaves(type, "FLEET")) return gc::ActorCombatRole::fleet;
    if (behaves(type, "TRANSPORT")) return gc::ActorCombatRole::transport;
    if (behaves(type, "SQUADRON") || behaves(type, "DUMMY_SPACE_FIGHTER_SQUADRON")) return gc::ActorCombatRole::squadron;
    return gc::ActorCombatRole::ordinary;
}
bool creates_nothing(const StartingForceInputs& inputs, gc::TypeId id) {
    return std::binary_search(inputs.creates_nothing.begin(), inputs.creates_nothing.end(), id);
}
bool omitted_composite(const StartingForceInputs& inputs, const gc::NestedCreationSetup& creation, gc::TypeId id) {
    const auto* source = original(inputs, id);
    if (!source || (!behaves(*source, "DUMMY_GROUND_COMPANY") && !behaves(*source, "DUMMY_SPACE_FIGHTER_SQUADRON")))
        return false;
    const auto row = std::lower_bound(creation.types.begin(), creation.types.end(), id,
        [](const auto& value, auto key) { return value.type < key; });
    return row != creation.types.end() && row->type == id && row->role == gc::NestedCreationRole::other;
}
} // namespace

template<class ResolveIdentity>
static core::Result<gc::NestedCreationSetup> prepare_nested_creation_impl(const StartingForceInputs& inputs,
    core::LoadNoteBuffer* notes, std::set<gc::TypeId>* omitted, ResolveIdentity resolve_identity) {
    gc::NestedCreationSetup result; result.fleet_type = inputs.fleet_type; result.squadron_type = inputs.squadron_type;
    std::size_t remaining = gc::galactic_max_objects;
    for (const auto& binding : inputs.bindings) {
        const auto* source = original(inputs, binding.id); const auto* live = runtime(inputs, binding.id);
        if (!source || !live) return refuse<gc::NestedCreationSetup>("missing nested original/runtime binding");
        gc::NestedCreationType row; row.type = binding.id;
        row.skips_combat = live->skips_combat; row.always_spawn_in_orbit = live->always_spawn_in_orbit;
        row.combat_role = combat_role(*source); row.abilities = live->abilities;
        if (behaves(*source, "TRANSPORT")) row.role = gc::NestedCreationRole::transport;
        if (behaves(*source, "DUMMY_GROUND_COMPANY")) {
            row.role = gc::NestedCreationRole::company; row.transport = resolve_identity(source->company_transport);
        } else if (behaves(*source, "DUMMY_SPACE_FIGHTER_SQUADRON")) row.role = gc::NestedCreationRole::squadron;
        const auto& members = row.role == gc::NestedCreationRole::company ? source->company_units : source->squadron_units;
        bool degraded = members.size() > remaining;
        for (const auto& name : members) {
            const auto id = resolve_identity(name);
            if (!id) { degraded = true; continue; }
            if (!remaining) break;
            row.members.push_back(id);
            --remaining;
        }
        if ((row.role == gc::NestedCreationRole::company && !row.transport) // CGS-31: members are optional
            || (row.role == gc::NestedCreationRole::squadron && row.members.empty())) degraded = true;
        if (degraded) {
            campaign_type_note(notes, "EAWR-LOAD-1032", *source, "Nested_Members", std::to_string(members.size()),
                "invalid or over-budget template omitted", "unknown", core::LoadCategory::unknown_degrade, core::LoadAction::skipped_object);
            if (omitted) omitted->insert(row.type);
            row.role = gc::NestedCreationRole::other; row.transport = 0; row.members.clear();
        }
        result.types.push_back(std::move(row));
    }
    for (const auto& row : inputs.relations) result.relations.push_back({row.player, row.other, row.enemy});
    return core::Result<gc::NestedCreationSetup>::success(std::move(result));
}

core::Result<gc::NestedCreationSetup> prepare_nested_creation(const StartingForceInputs& inputs,
    core::LoadNoteBuffer* notes, std::set<gc::TypeId>* omitted) {
    return prepare_nested_creation_impl(inputs, notes, omitted,
        [&](std::string_view name) { return identity(inputs, name); });
}

core::Result<gc::NestedCreationSetup> prepare_initial_nested_creation(const StartingForceInputs& inputs,
    core::LoadNoteBuffer* notes, std::set<gc::TypeId>* omitted) {
    // find() selects the first ASCII-case-insensitive type; identity() then
    // selects the first binding resolving to that exact type. Preserve both.
    std::map<std::string, const units::GalacticType*> by_name;
    for (const auto& type : inputs.types.types) by_name.try_emplace(core::to_lower(type.name), &type);
    std::map<const units::GalacticType*, gc::TypeId> by_type;
    for (const auto& binding : inputs.bindings) {
        const auto found = by_name.find(core::to_lower(binding.original_type));
        if (found != by_name.end()) by_type.try_emplace(found->second, binding.id);
    }
    return prepare_nested_creation_impl(inputs, notes, omitted, [&](std::string_view name) -> gc::TypeId {
        const auto found = by_name.find(core::to_lower(name));
        if (found == by_name.end()) return 0;
        const auto bound = by_type.find(found->second);
        return bound == by_type.end() ? 0 : bound->second;
    });
}

void omit_unusable_templates(gc::NestedCreationSetup& creation, std::set<gc::TypeId>& omitted) {
    auto& nested_types = creation.types;
    for (const auto& row : nested_types) if (row.role == gc::NestedCreationRole::company) {
        const auto transport = std::lower_bound(nested_types.begin(), nested_types.end(), row.transport,
            [](const auto& type, auto id) { return type.type < id; });
        if (transport == nested_types.end() || transport->type != row.transport || transport->role != gc::NestedCreationRole::transport)
            omitted.insert(row.type);
    }
    const auto squadron = creation.squadron_type;
    if (std::none_of(nested_types.begin(), nested_types.end(), [&](const auto& row) { return row.type == squadron; }))
        for (const auto& row : nested_types) if (row.role == gc::NestedCreationRole::squadron)
            omitted.insert(row.type);
    std::map<gc::TypeId, std::vector<gc::TypeId>> parents;
    for (const auto& row : nested_types) for (auto member : row.members) parents[member].push_back(row.type);
    std::vector<gc::TypeId> pending(omitted.begin(), omitted.end());
    for (std::size_t i = 0; i < pending.size(); ++i) for (auto parent : parents[pending[i]])
        if (omitted.insert(parent).second) pending.push_back(parent);
    for (auto& row : nested_types) if (omitted.contains(row.type)) {
        row.role = gc::NestedCreationRole::other; row.members.clear(); row.transport = 0;
    }
}

core::Result<InitialCampaignRelations> prepare_initial_campaign_relations(
    const data::galactic::GalacticData& data, std::span<const CampaignPlayerBinding> players) {
    InitialCampaignRelations result;
    std::vector<const data::galactic::Faction*> factions;
    gc::PlayerId previous{};
    for (const auto& player : players) {
        const auto* faction = data.faction(player.faction);
        if (!faction || player.player.player_id <= previous)
            return refuse<InitialCampaignRelations>("missing faction or unordered player relation input");
        previous = player.player.player_id; factions.push_back(faction);
    }
    const auto matches = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
            const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
            return upper(x) == upper(y);
        });
    };
    for (std::size_t i = 0; i < players.size(); ++i) for (std::size_t j = 0; j < players.size(); ++j) {
        bool ally = i == j, hostile = false;
        if (i != j && !factions[i]->is_neutral.value_or(false) && !factions[j]->is_neutral.value_or(false)) {
            ally = factions[i] == factions[j] || std::any_of(factions[i]->allies.begin(), factions[i]->allies.end(),
                [&](const auto& name) { return matches(name, factions[j]->name); });
            // Same faction bypasses the list scan; otherwise enemies overwrite allies.
            if (factions[i] != factions[j]) hostile = std::any_of(factions[i]->enemies.begin(), factions[i]->enemies.end(),
                [&](const auto& name) { return matches(name, factions[j]->name); });
            if (hostile) ally = false;
        }
        const auto a = players[i].player.player_id, b = players[j].player.player_id;
        result.control.push_back({a, b, ally}); result.placement.push_back({a, b, hostile});
    }
    return core::Result<InitialCampaignRelations>::success(std::move(result));
}

core::Result<StartingForceInputs> prepare_initial_starting_force_inputs(const units::GalacticTypeTable& types,
    std::span<const FleetTypeBinding> bindings, std::span<const StartingForceRelation> relations,
    gc::TypeId fleet_type, gc::TypeId squadron_type) {
    StartingForceInputs result; result.bindings.assign(bindings.begin(), bindings.end());
    result.relations.assign(relations.begin(), relations.end());
    result.fleet_type = fleet_type; result.squadron_type = squadron_type;
    // The owners with an unusable stealth value, collected once: every bound type asks for its own below.
    std::set<std::string_view> invalid_stealth;
    for (const auto& issue : types.issues) if (issue.kind == data::galactic::IssueKind::bad_value
            && (issue.tag == "Abilities/Galactic_Stealth_Ability/Initially_Enabled" || issue.tag == "Evade_Detection_Chance"))
        invalid_stealth.insert(issue.owner);
    gc::TypeId previous{};
    for (const auto& binding : bindings) {
        if (binding.id <= previous) return refuse<StartingForceInputs>("unordered or zero original identity");
        previous = binding.id;
        auto resolved = units::resolve_initial_galactic_type(types, binding.original_type);
        if (!resolved) return core::Result<StartingForceInputs>::failure(resolved.error());
        if (invalid_stealth.contains(resolved.value().name))
            return refuse<StartingForceInputs>(binding.original_type + ": invalid authored galactic stealth value");
        bool skips = false; gc::ActorAbilityState state;
        state.present = !resolved.value().initial_stealth.empty() || behaves(resolved.value(), "SPECIAL_ABILITIES");
        for (const auto& ability : resolved.value().initial_stealth) {
            if (!ability.initially_enabled.value_or(true)) continue;
            // WGM-160: specific-handler validation corrects other styles to automatic.
            skips = true; state.combat_skip = true; state.self_target = true;
            state.evade_chance = std::clamp(ability.evade_chance.value_or(sim::math::Fixed{}),
                sim::math::Fixed{}, sim::math::Fixed::from_raw(sim::math::Fixed::scale));
        }
        result.runtime_types.push_back({binding.id, skips, *resolved.value().always_spawn_in_orbit, state});
        result.types.types.push_back(std::move(resolved).value());
    }
    result.types.rebuild_name_index();
    if (!fleet_type || !squadron_type || !original(result, fleet_type) || !original(result, squadron_type))
        return refuse<StartingForceInputs>("missing fleet/squadron original identity");
    return core::Result<StartingForceInputs>::success(std::move(result));
}

core::Result<MovementInputs> prepare_initial_movement_inputs(const StartingForceInputs& inputs,
    const data::galactic::GalacticData& data, std::span<const MovementPlayerBinding> players, core::LoadNoteBuffer* notes) {
    std::vector<MovementTypeBinding> bindings;
    for (const auto& binding : inputs.bindings) {
        const auto* type = original(inputs, binding.id);
        const auto* live = runtime(inputs, binding.id);
        if (!type || !live || !type->hyperspace_capable) return refuse<MovementInputs>("missing resolved initial movement type");
        const bool fleet = behaves(*type, "FLEET"), squadron = behaves(*type, "SQUADRON") || behaves(*type, "DUMMY_SPACE_FIGHTER_SQUADRON"),
            transport = behaves(*type, "TRANSPORT");
        bindings.push_back({binding.id, binding.original_type, *type->hyperspace_capable, squadron, fleet, live->skips_combat, transport});
    }
    return build_movement_inputs(inputs.types, data, bindings, players, notes);
}

// CGS-09: creation tests the dummy behaviours in this order, and the first one decides what a type becomes.
enum class PlacementKind { none, ground_base, star_base, ground_structure, orbital_structure, company, squadron, starship };
static PlacementKind placement_kind(const units::GalacticType& type) {
    if (behaves(type, "DUMMY_GROUND_BASE")) return PlacementKind::ground_base;
    if (behaves(type, "DUMMY_STAR_BASE")) return PlacementKind::star_base;
    if (behaves(type, "DUMMY_GROUND_STRUCTURE")) return PlacementKind::ground_structure;
    if (behaves(type, "DUMMY_ORBITAL_STRUCTURE")) return PlacementKind::orbital_structure; // the debug build's token for a space special structure
    if (behaves(type, "DUMMY_GROUND_COMPANY")) return PlacementKind::company;
    if (behaves(type, "DUMMY_SPACE_FIGHTER_SQUADRON")) return PlacementKind::squadron;
    if (behaves(type, "DUMMY_STARSHIP")) return PlacementKind::starship;
    return PlacementKind::none;
}

// `creation` is the resolved nested-creation table, read in place: it lists every type, so a copy per creation is most of the
// creation's cost. Null when the caller has none (the context's own member is not read here).
static core::Result<StartingForcePlacement> place_starting_force_once(const StartingForceInputs& inputs,
    const StartingForceRequest& request, sim::EntityId first_free, const gc::GalacticSetup& setup,
    const CampaignPlacementContext& context, const gc::NestedCreationSetup* const creation,
    const std::function<core::Result<bool>(const gc::Fleet&)>& combat_skip) {
    const auto* type = original(inputs, request.type);
    const auto planet = std::find_if(context.control.planets.begin(), context.control.planets.end(),
        [&](const auto& row) { return row.planet == request.planet; });
    const auto production = std::find_if(context.production.planets.begin(), context.production.planets.end(),
        [&](const auto& row) { return row.planet == request.planet; });
    if (!type || inputs.types.find(request.original_type) != type || planet == context.control.planets.end()
        || production == context.production.planets.end() || !request.owner || !first_free)
        return refuse<StartingForcePlacement>("missing original binding or planet presence");
    StartingForcePlacement out; out.next_id = first_free;
    const auto allocate = [&]() -> sim::EntityId {
        if (out.next_id == std::numeric_limits<sim::EntityId>::max()) return 0;
        return out.next_id++;
    };
    const auto metadata = [&](gc::FleetMember member, gc::TypeId original_type, sim::EntityId parent) {
        out.originals.push_back({member.id, original_type, request.owner, request.planet, parent, false, false, member.type, 0, gc::ActorCombatRole::unavailable, {}, {}});
    };
    // WGM-134: creation names the first orbit slot itself, whatever stands there; the open-slot chooser (WGM-35) runs only
    // when a fleet is linked without a slot (an arrival, an orbit recheck, the relink after a story unit reward).
    const auto fleet = [&](gc::FleetMember member, sim::EntityId id) {
        out.fleets.push_back({id, request.owner, request.planet, {member}, 0, {}});
        metadata({id, inputs.fleet_type}, inputs.fleet_type, request.planet);
    };
    const auto made = placement_kind(*type);
    if (made == PlacementKind::ground_base)
        return refuse<StartingForcePlacement>("CGS-03 direct ground-base dispatch asserts in the debug build");
    if (made == PlacementKind::star_base) {
        if (!type->base_level || *type->base_level < 1 || *type->base_level > std::max<std::int64_t>(production->maximum_space_level, 5))
            return refuse<StartingForcePlacement>("missing or invalid authored starbase level");
        if (*type->base_level < 2) {
            // CGS-10: Init of a base below level two clears the planet's space special structures.
            out.clear_space_structures = true;
            for (const auto& object : production->objects) if (object.domain == gc::ProductionDomain::ground && object.kind == gc::ProductionKind::structure) {
                const auto* source = original(inputs, object.type);
                if (!source) return refuse<StartingForcePlacement>("missing special-structure Political_Control");
                auto resolved = units::resolve_initial_galactic_type(inputs.types, source->name);
                if (!resolved) return core::Result<StartingForcePlacement>::failure(resolved.error());
                if (resolved.value().political_control->raw() != 0) out.special_control.push_back(*resolved.value().political_control);
            }
            if (out.special_control.size() > 3) return refuse<StartingForcePlacement>("special-control category overflow");
        }
        // WGS-180: every admitted record overwrites the base, including equal or
        // lower levels and a different supplied owner. Authored order wins.
        out.starbase = gc::ControlBase{request.owner, static_cast<std::uint32_t>(*type->base_level)};
        out.starbase_type = request.type;
        out.constructed.push_back({request.type, static_cast<std::uint32_t>(*type->base_level), 0});
        return core::Result<StartingForcePlacement>::success(std::move(out));
    }
    const bool ground_structure = made == PlacementKind::ground_structure;
    if (ground_structure || made == PlacementKind::orbital_structure) {
        if (ground_structure && !planet->surface_accessible)
            return core::Result<StartingForcePlacement>::success(std::move(out));
        const auto domain = ground_structure ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
        const auto count = std::count_if(production->objects.begin(), production->objects.end(),
            [&](const auto& object) { return object.domain == domain && object.kind == gc::ProductionKind::structure; });
        // CGS-20: direct creation retains excess structures. The debug build's
        // capacity diagnostic follows insertion and does not undo it.
        const auto id = allocate();
        if (!id) return refuse<StartingForcePlacement>("allocation frontier exhausted");
        out.structures.push_back({id, request.type, request.owner, {}, domain, gc::ProductionKind::structure});
        out.primary = id;
        metadata({id, request.type}, request.type, request.planet);
        if (ground_structure) out.ground_base = gc::ControlBase{request.owner,
            static_cast<std::uint32_t>(std::min<std::int64_t>(count + 1, 5))};
        auto objects = production->objects;
        objects.push_back(out.structures.front());
        for (const auto layer : {gc::ProductionDomain::ground, gc::ProductionDomain::space})
            for (const auto& object : objects) if (object.domain == layer && object.kind == gc::ProductionKind::structure) {
                const auto* source = original(inputs, object.type);
                if (!source)
                    return refuse<StartingForcePlacement>("missing special-structure Political_Control");
                auto resolved = units::resolve_initial_galactic_type(inputs.types, source->name);
                if (!resolved) return core::Result<StartingForcePlacement>::failure(resolved.error());
                if (resolved.value().political_control->raw() != 0) out.special_control.push_back(*resolved.value().political_control);
            }
        if (out.special_control.size() > 3) return refuse<StartingForcePlacement>("special-control category overflow");
    } else if (made == PlacementKind::company || made == PlacementKind::squadron) {
        // Root prepares these once; standalone placement callers use the same adapter.
        std::optional<gc::NestedCreationSetup> fallback;
        if (!creation) {
            auto prepared = prepare_nested_creation(inputs);
            if (!prepared) return core::Result<StartingForcePlacement>::failure(prepared.error());
            fallback = std::move(prepared).value();
        }
        auto nested = gc::place_nested_force(creation ? *creation : *fallback, request.type, request.owner, request.planet,
            first_free, setup.fleets, context.movement, context.control, combat_skip);
        if (!nested) return core::Result<StartingForcePlacement>::failure(nested.error());
        out.next_id = nested.value().next_id;
        out.fleets = std::move(nested.value().fleets); out.contents = std::move(nested.value().contents);
        out.landed = std::move(nested.value().landed); out.originals = std::move(nested.value().originals);
        // WGM-133/134: a company returns its transport; a squadron returns its outer fleet.
        out.primary = made == PlacementKind::company ? first_free : out.fleets.front().id;
    } else if (made == PlacementKind::starship) {
        const auto outer = allocate(); const gc::FleetMember ship{allocate(), request.type};
        fleet(ship, outer); metadata(ship, request.type, outer);
        // A single ship with the transport behaviour carries nothing, but it still has its own (empty) cargo row, as a
        // company's transport does: every reader of a transport asks for it.
        if (behaves(*type, "TRANSPORT")) out.contents.push_back({ship.id, {}});
        out.primary = outer;
    }
    // CGS-09: a type with none of the creation classes (a ground unit that no company carries, spawned by a story) creates
    // nothing. The original logs an unknown type and goes on with the next record or reward; its additional creation
    // still follows, as it does for every primary result.
    if (!original(inputs, inputs.fleet_type) && !out.fleets.empty())
        return refuse<StartingForcePlacement>("unbound outer fleet original type");
    if (!out.next_id || std::any_of(out.originals.begin(), out.originals.end(), [](const auto& row) { return !row.id; }))
        return refuse<StartingForcePlacement>("allocation frontier exhausted");
    // A campaign start records these fleets directly in the setup, before live insertion.
    if (!out.fleets.empty() && setup.movement) {
        const auto site = std::find_if(setup.planets.begin(), setup.planets.end(),
            [&](const auto& row) { return row.id == request.planet; });
        if (site != setup.planets.end()) for (auto& row : out.fleets)
            if (auto placed = gc::place_fleet_in_orbit(row.motion, site->position); !placed)
                return core::Result<StartingForcePlacement>::failure(placed.error());
    }
    out.created = out.next_id != first_free;
    if (out.primary) out.constructed.push_back({request.type, 0, out.fleets.size()}); // RGC-91: a null creation reports nothing
    std::sort(out.originals.begin(), out.originals.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    for (auto& actor : out.originals) {
        const auto* current = original(inputs, actor.current_type);
        const auto* initialized = runtime(inputs, actor.current_type);
        if (!current || !initialized) return refuse<StartingForcePlacement>("actor constructor facts unavailable");
        actor.combat_role = combat_role(*current); actor.abilities = initialized->abilities;
        actor.garrison = false; // GAG-01: ordinary GC construction has no tactical spawn/escort grant.
    }
    return core::Result<StartingForcePlacement>::success(std::move(out));
}

static core::Result<StartingForcePlacement> place_starting_force_checked(const StartingForceInputs&,
    const StartingForceRequest&, sim::EntityId, const gc::GalacticSetup&, CampaignPlacementContext,
    const gc::NestedCreationSetup*, const std::function<core::Result<bool>(const gc::Fleet&)>&);

// The running game takes the placement that the campaign start takes. What the chain cleared again (CGS-10) was decided there; here
// its rows only leave the ones that enter the galaxy.
static gc::GalacticSession::NativeForcePlacement native_placement(const StartingForcePlacement& row, const sim::EntityId primary) {
    gc::GalacticSession::NativeForcePlacement out{row.next_id, row.fleets, row.contents, row.landed, row.structures, {},
        row.starbase, row.ground_base, row.starbase_type, row.special_control, primary, row.clear_space_structures,
        row.constructed, false, {}};
    for (const auto& actor : row.originals) {
        const auto& gone = row.cleared_structures;
        (std::find(gone.begin(), gone.end(), actor.id) == gone.end() ? out.originals : out.cleared_structures).push_back(actor);
    }
    return out;
}

sim::galactic::GalacticSession::NativeForceBuilder stock_native_force_builder(
    std::shared_ptr<const StartingForceInputs> inputs, gc::GalacticSession::NativeProductionRequest request) {
    return [inputs = std::move(inputs), request](const gc::GalacticSnapshot& snapshot, sim::EntityId frontier) {
        using Result = core::Result<gc::GalacticSession::NativeForcePlacement>;
        if (!inputs || !snapshot.control() || !snapshot.movement() || !snapshot.production())
            return refuse<gc::GalacticSession::NativeForcePlacement>("native placement requires rebuilt original inputs and live presence");
        if (snapshot.production()->nested_creation && omitted_composite(*inputs, *snapshot.production()->nested_creation, request.type)) {
            gc::GalacticSession::NativeForcePlacement skipped{}; skipped.next_id = frontier;
            return core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(skipped));
        }
        const auto binding = std::find_if(inputs->bindings.begin(), inputs->bindings.end(),
            [&](const auto& row) { return row.id == request.type; });
        if (binding == inputs->bindings.end() && creates_nothing(*inputs, request.type)) {
            gc::GalacticSession::NativeForcePlacement skipped{}; skipped.next_id = frontier;
            return core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(skipped));
        }
        if (binding == inputs->bindings.end()) return refuse<gc::GalacticSession::NativeForcePlacement>("native placement original type is unbound");
        gc::GalacticSetup setup;
        setup.fleets.assign(snapshot.fleets().begin(), snapshot.fleets().end());
        setup.planets.assign(snapshot.planets().begin(), snapshot.planets().end());
        setup.control = *snapshot.control(); setup.movement = *snapshot.movement();
        CampaignPlacementContext context;
        context.control = *setup.control; context.movement = *setup.movement; context.production = *snapshot.production();
        auto placed = place_starting_force(*inputs, {request.planet, request.player, request.type, binding->original_type, false, {}}, frontier, setup, context,
            [&](const gc::Fleet& fleet) { return gc::fleet_combat_skip(fleet, snapshot.actor_records(), snapshot.movement()); });
        if (!placed) return Result::failure(placed.error());
        const auto& row = placed.value();
        if (!row.detached_units.empty()) return refuse<gc::GalacticSession::NativeForcePlacement>("native detached placement requires its owning service");
        return Result::success(native_placement(row, row.primary));
    };
}

static core::Result<gc::GalacticSession::NativeForcePlacement> stock_native_shadow_placement(
    const std::shared_ptr<const StartingForceInputs>& inputs, const gc::GalacticSession::NativeProductionRequest& request,
    const gc::GalacticSession::NativeForceView& view, sim::EntityId frontier) {
    using Result = core::Result<gc::GalacticSession::NativeForcePlacement>;
    if (!inputs || view.planet.id != request.planet)
        return refuse<gc::GalacticSession::NativeForcePlacement>("native shadow placement requires its original inputs and staging planet");
    if (omitted_composite(*inputs, view.creation, request.type)) {
        gc::GalacticSession::NativeForcePlacement skipped{}; skipped.next_id = frontier;
        return Result::success(std::move(skipped));
    }
    const auto binding = std::find_if(inputs->bindings.begin(), inputs->bindings.end(),
        [&](const auto& row) { return row.id == request.type; });
    if (binding == inputs->bindings.end() && creates_nothing(*inputs, request.type)) {
        gc::GalacticSession::NativeForcePlacement skipped{}; skipped.next_id = frontier;
        return Result::success(std::move(skipped));
    }
    if (binding == inputs->bindings.end()) return refuse<gc::GalacticSession::NativeForcePlacement>("native shadow original type is unbound");
    gc::GalacticSetup setup;
    setup.fleets.assign(view.orbit.begin(), view.orbit.end());
    setup.planets.push_back(view.planet);
    CampaignPlacementContext context;
    context.control.max_ground_forces = view.maximum_ground_forces;
    context.control.planets.push_back(view.presence);
    context.movement.contents.assign(view.contents.begin(), view.contents.end());
    context.production.planets.push_back(view.production);
    setup.control = context.control; setup.movement = context.movement;
    auto placed = place_starting_force_checked(*inputs, {request.planet, request.player, request.type, binding->original_type, false, {}},
        frontier, setup, std::move(context), &view.creation, view.combat_skip);
    if (!placed) return Result::failure(placed.error());
    const auto& row = placed.value();
    if (!row.detached_units.empty()) return refuse<gc::GalacticSession::NativeForcePlacement>("native detached placement requires its owning service");
    return Result::success(native_placement(row, {}));
}
gc::GalacticSession::NativeShadowForceBuilder stock_native_force_shadow_builder(
    std::shared_ptr<const StartingForceInputs> inputs, gc::GalacticSession::NativeProductionRequest request) {
    return [inputs = std::move(inputs), request](const gc::GalacticSession::NativeForceView& view, sim::EntityId frontier) {
        return stock_native_shadow_placement(inputs, request, view, frontier);
    };
}
gc::GalacticSession::NativeReconciledForceBuilder stock_native_force_reconciliation_builder(
    std::shared_ptr<const StartingForceInputs> inputs, gc::GalacticSession::NativeProductionRequest request) {
    return [inputs = std::move(inputs), request](const gc::GalacticSession::NativeForceView& view, sim::EntityId frontier) {
        using Result = core::Result<std::optional<gc::GalacticSession::NativeForcePlacement>>;
        auto placed = stock_native_shadow_placement(inputs, request, view, frontier);
        if (!placed) return Result::failure(placed.error());
        return Result::success(std::move(placed).value());
    };
}
static core::Result<StartingForcePlacement> place_starting_force_checked(const StartingForceInputs& inputs,
    const StartingForceRequest& request, sim::EntityId first_free, const gc::GalacticSetup& setup,
    CampaignPlacementContext presence, const gc::NestedCreationSetup* const creation,
    const std::function<core::Result<bool>(const gc::Fleet&)>& combat_skip) {
    auto staged = setup;
    staged.control = presence.control; staged.movement = presence.movement;
    StartingForcePlacement result; result.next_id = first_free;
    std::set<gc::TypeId> chain;
    auto current = request;
    for (unsigned depth = 0; ; ++depth) {
        if (creation && omitted_composite(inputs, *creation, current.type))
            break;
        if (depth >= 32 || !chain.insert(current.type).second)
            return refuse<StartingForcePlacement>("cyclic or excessive additional creation chain");
        const auto reader = [&](const gc::Fleet& fleet) -> core::Result<bool> {
            const auto& actors = presence.census.objects;
            const auto at = std::lower_bound(actors.begin(), actors.end(), fleet.id,
                [](const auto& row, auto key) { return row.id < key; });
            if (at != actors.end() && at->id == fleet.id)
                return gc::fleet_combat_skip(fleet, actors, &presence.movement);
            return combat_skip(fleet);
        };
        auto placed = place_starting_force_once(inputs, current, result.next_id, staged, presence, creation,
            combat_skip ? std::function<core::Result<bool>(const gc::Fleet&)>(reader) : std::function<core::Result<bool>(const gc::Fleet&)>{});
        if (!placed) return placed;
        const auto& part = placed.value();
        staged.fleets.insert(staged.fleets.end(), part.fleets.begin(), part.fleets.end());
        if (auto applied = apply_starting_force_placement(inputs, current, part, staged, presence); !applied)
            return core::Result<StartingForcePlacement>::failure(applied.error());
        if (depth == 0) result.primary = part.primary; // WGM-135: recursive success is never primary success.
        result.next_id = part.next_id; result.created |= part.created;
        const auto earlier_fleets = result.fleets.size();
        result.fleets.insert(result.fleets.end(), part.fleets.begin(), part.fleets.end());
        result.contents.insert(result.contents.end(), part.contents.begin(), part.contents.end());
        result.landed.insert(result.landed.end(), part.landed.begin(), part.landed.end());
        if (part.clear_space_structures) {
            // CGS-10: the per-part apply above cleared them from the staged copy; the combined result is applied once, so
            // drop the ones an earlier chain part placed here too.
            const auto is_space = [](const auto& object) {
                return object.domain == gc::ProductionDomain::space && object.kind == gc::ProductionKind::structure;
            };
            for (const auto& object : result.structures) if (is_space(object)) result.cleared_structures.push_back(object.id);
            result.structures.erase(std::remove_if(result.structures.begin(), result.structures.end(), is_space), result.structures.end());
        }
        result.structures.insert(result.structures.end(), part.structures.begin(), part.structures.end());
        result.originals.insert(result.originals.end(), part.originals.begin(), part.originals.end());
        if (part.starbase) { result.starbase = part.starbase; result.starbase_type = part.starbase_type; }
        if (part.ground_base) result.ground_base = part.ground_base;
        if (!part.structures.empty() || part.clear_space_structures) result.special_control = part.special_control;
        result.clear_space_structures |= part.clear_space_structures;
        for (auto made : part.constructed) { made.fleets += earlier_fleets; result.constructed.push_back(made); }
        const auto* source = original(inputs, current.type);
        // WGEP-84 / ET-T053: Create_Additional_Object is an engine tag with
        // no stock XML use; direct creation retains the supplied owner.
        if (source->additional_creation_type.empty()) break;
        current.type = identity(inputs, source->additional_creation_type);
        current.original_type = source->additional_creation_type;
        if (!current.type) return refuse<StartingForcePlacement>("unbound additional creation type");
    }
    return core::Result<StartingForcePlacement>::success(std::move(result));
}
core::Result<StartingForcePlacement> place_starting_force(const StartingForceInputs& inputs,
    const StartingForceRequest& request, sim::EntityId first_free, const gc::GalacticSetup& setup,
    const CampaignPlacementContext& context, const std::function<core::Result<bool>(const gc::Fleet&)>& combat_skip) {
    const auto* creation = context.production.nested_creation ? &*context.production.nested_creation : nullptr;
    // Only a subsequent creation needs to see a private commit of this placement.
    // The single dispatch already checks both planet records. It reads fleets from
    // setup and movement/control from context, just like the staged copies above.
    // Keep omission, additional creations and the combat reader on the full path.
    if (!combat_skip) {
        const auto* source = original(inputs, request.type);
        if (source && source->additional_creation_type.empty()
            && (!creation || !omitted_composite(inputs, *creation, request.type)))
            return place_starting_force_once(inputs, request, first_free, setup, context, creation, {});
    }
    return place_starting_force_checked(inputs, request, first_free, setup, context, creation, combat_skip);
}

core::Result<void> apply_starting_force_placement(const StartingForceInputs&,
    const StartingForceRequest& request, const StartingForcePlacement& placed,
    gc::GalacticSetup& setup, CampaignPlacementContext& context) {
    if (!setup.control || !setup.movement) return refuse<void>("placement context is absent");
    auto planet = std::find_if(setup.control->planets.begin(), setup.control->planets.end(),
        [&](const auto& row) { return row.planet == request.planet; });
    auto production = std::find_if(context.production.planets.begin(), context.production.planets.end(),
        [&](const auto& row) { return row.planet == request.planet; });
    if (planet == setup.control->planets.end() || production == context.production.planets.end())
        return refuse<void>("planet presence is absent");
    if (placed.starbase) {
        planet->starbase = *placed.starbase; production->starbase_type = placed.starbase_type;
        production->space_level = placed.starbase->level; production->starbase_owner = placed.starbase->owner;
    }
    if (placed.ground_base) { planet->ground_base = *placed.ground_base; production->ground_level = placed.ground_base->level; }
    if (placed.clear_space_structures) {
        // CGS-10: the cleared objects leave the production list and the census.
        std::set<sim::EntityId> cleared;
        for (const auto& object : production->objects)
            if (object.domain == gc::ProductionDomain::space && object.kind == gc::ProductionKind::structure) cleared.insert(object.id);
        production->objects.erase(std::remove_if(production->objects.begin(), production->objects.end(),
            [&](const auto& object) { return cleared.contains(object.id); }), production->objects.end());
        context.census.objects.erase(std::remove_if(context.census.objects.begin(), context.census.objects.end(),
            [&](const auto& object) { return cleared.contains(object.id); }), context.census.objects.end());
    }
    if (!placed.structures.empty() || placed.clear_space_structures) planet->special_control = placed.special_control;
    planet->landed.insert(planet->landed.end(), placed.landed.begin(), placed.landed.end());
    production->objects.insert(production->objects.end(), placed.structures.begin(), placed.structures.end());
    context.census.objects.insert(context.census.objects.end(), placed.originals.begin(), placed.originals.end());
    context.census.objects.erase(std::remove_if(context.census.objects.begin(), context.census.objects.end(),
        [&](const auto& object) { return std::find(placed.cleared_structures.begin(), placed.cleared_structures.end(), object.id)
            != placed.cleared_structures.end(); }), context.census.objects.end());
    setup.movement->contents.insert(setup.movement->contents.end(), placed.contents.begin(), placed.contents.end());
    std::sort(setup.movement->contents.begin(), setup.movement->contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
    std::sort(context.census.objects.begin(), context.census.objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    context.control = *setup.control; context.movement = *setup.movement;
    return core::Result<void>::success();
}

bool home_has_production(const CampaignSetupPlan& plan, const data::galactic::GalacticData& data, const gc::PlanetId home) {
    const auto at = std::find_if(plan.locations().begin(), plan.locations().end(),
        [&](const auto& location) { return location.planet && location.planet->id == home; });
    const auto* source = at == plan.locations().end() ? nullptr : data.planet(at->original_type);
    const auto produces = [](const std::vector<std::string>& behaviors) {
        return std::any_of(behaviors.begin(), behaviors.end(), [](const auto& name) { return core::iequals(name, "PRODUCTION"); });
    };
    return source && (produces(source->behaviors) || produces(source->galactic_behaviors));
}

std::vector<gc::GalacticSession::StoryCreationNotice> starting_creation_notices(const CampaignSetupPlan& plan,
    const data::galactic::GalacticData& data, const gc::GalacticSession& world) {
    using Built = gc::GalacticSession::ConstructStoryNotice;
    std::vector<gc::GalacticSession::StoryCreationNotice> notices;
    const auto view = world.snapshot();
    if (!view || !view->production()) return notices; // a galaxy that was never given its starting forces
    std::map<std::string, gc::TypeId> types;
    for (const auto& binding : plan.type_bindings()) types.try_emplace(core::to_lower(binding.original_type), binding.id);
    const auto orbital = [&](const gc::TypeId type) {
        const auto* source = plan.original_type(type);
        return source && placement_kind(*source) == PlacementKind::orbital_structure;
    };
    // The world shows what stands after the whole start. Only a space structure placed at a planet can be gone again (CGS-10), so
    // the walk itself keeps the ones that stand at each moment; everything else is found in the world, in the order it was made.
    struct Structure { gc::PlanetId planet{}; gc::PlayerId owner{}; gc::TypeId type{}; };
    std::vector<Structure> structures;
    auto creations = world.story_creations();
    std::erase_if(creations, [&](const auto& row) { return orbital(row.type); });
    auto next = creations.begin();
    // One admitted record and its additional creations, as place_starting_force_checked made them, for `player`; `owner` is the
    // planet's at that moment. Returns whether the record made an object (a star base is none).
    const auto place = [&](const gc::PlanetId planet, gc::TypeId type, const gc::PlayerId player, const gc::PlayerId owner) {
        bool created = false;
        const auto& rows = view->production()->planets;
        const auto site = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == planet; });
        if (site == rows.end()) return created;
        for (std::set<gc::TypeId> chain; type && chain.insert(type).second;) {
            const auto* source = plan.original_type(type);
            if (!source) return created;
            const auto stands = [&] { return next != creations.end() && next->planet == planet && next->type == type; };
            const auto built = [&](const std::int64_t level) {
                Built notice{Built::Kind::built, owner, planet, type, {}, level != 0, 0};
                notices.push_back(notice);
                if (!level) return;
                notice.kind = Built::Kind::base_level; notice.level = level;
                notices.push_back(notice);
            };
            const auto kind = placement_kind(*source);
            if (kind == PlacementKind::star_base) {
                const auto level = source->base_level.value_or(0);
                if (level < 1 || level > std::max<std::int64_t>(site->maximum_space_level, 5)) return created; // the start left it out
                if (level < 2) std::erase_if(structures, [&](const auto& row) { return row.planet == planet; }); // CGS-10
                built(level);
            } else if (kind == PlacementKind::orbital_structure) {
                structures.push_back({planet, player, type});
                created = true;
                built(0);
            } else if (kind == PlacementKind::ground_structure) {
                // One that is not there was never made (no surface); its additional creation still followed.
                if (stands()) { ++next; created = true; built(0); }
            } else if (kind != PlacementKind::none) { // a company, a squadron or a ship
                if (!stands()) return created; // an unusable template: the record ended here
                if (next->link) notices.push_back(std::move(*next->link));
                ++next; created = true;
                built(0);
            }
            if (source->additional_creation_type.empty()) return created;
            const auto additional = types.find(core::to_lower(source->additional_creation_type));
            type = additional == types.end() ? 0 : additional->second;
        }
        return created;
    };
    // The object budget leaves out one whole record and all that follow, bases and heroes too: nothing of them was made.
    auto cut = [record = std::uint64_t{}, first = world.setup().first_omitted_start_record]() mutable { return ++record == first; };
    for (const auto& force : plan.forces()) {
        if (cut()) return notices;
        place(force.planet, force.type, force.owner, 0); // every planet is still neutral (WGS-09)
    }
    // WGS-14: the heroes follow political control. CampaignRoot::create admits each at its own turn: the home has production, and
    // the player has no object of the type, down to what a container holds, and was not given that hero before.
    const auto actors = view->actor_records();
    const auto owns = [&](const gc::PlayerId player, const gc::TypeId type) {
        if (std::any_of(structures.begin(), structures.end(), [&](const auto& row) { return row.owner == player && row.type == type; })) return true;
        // The walk above answered for the space structures placed at a planet. One that a squadron holds counts like any object.
        const auto planets = view->planets();
        const auto placed_in_orbit = [&](const auto& actor) {
            return orbital(type) && std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == actor.container; });
        };
        // What the walk has not reached yet did not exist then. A company takes its identity before the fleet it orbits in.
        auto frontier = std::numeric_limits<sim::EntityId>::max();
        if (next != creations.end()) {
            frontier = next->id;
            for (const auto& actor : actors) if (actor.container == next->id) frontier = std::min(frontier, actor.id);
        }
        return std::any_of(actors.begin(), actors.end(), [&](const auto& actor) {
            return actor.id < frontier && actor.owner == player && actor.original_type == type && !placed_in_orbit(actor); });
    };
    std::set<std::pair<gc::PlayerId, gc::TypeId>> given;
    for (const auto& hero : plan.multiplayer_heroes()) {
        if (cut()) return notices;
        const auto planets = view->planets();
        const auto home = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == hero.home; });
        const std::pair original{hero.player, hero.original_type_id};
        if (home == planets.end() || !home_has_production(plan, data, hero.home) || given.contains(original)
            || owns(hero.player, hero.original_type_id)) continue;
        if (place(hero.home, hero.original_type_id, hero.player, home->owner)) given.insert(original);
    }
    return notices;
}
} // namespace eawr::campaign
