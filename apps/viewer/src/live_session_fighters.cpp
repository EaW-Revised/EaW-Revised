#include "eawr/battle/start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/load_profile.hpp"
#include "live_session_view.hpp"
#include "ability_shells.hpp"
#include "eawr/presentation/ui/pads.hpp"

#include "shutdown_trace.hpp"
#include "frame_timer.hpp"
#include "campaign_warm_arrivals.hpp"
#include "hangar_warm_plan.hpp"
#include "restored_roster_warm.hpp"
#include "reserve_warm_plan.hpp"
#include "destruction_survivor_warm.hpp"
#include "eawr/presentation/godot/device_budget.hpp"

#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/space/population_index.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"

#include "viewer_path.hpp"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <new>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "live_session_internal.hpp"

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

bool LiveSessionView::squadron_launched(const sim::EntityId container) const {
    // WU-37: use published launch provenance, independent of when the team first appeared.
    if (!battle_frame_.latest) return false;
    const auto instances = battle_frame_.latest->instances();
    const auto found = std::lower_bound(instances.begin(), instances.end(), container,
        [](const tactical::TacticalInstance& instance, const sim::EntityId id) { return instance.entity_id < id; });
    return found != instances.end() && found->entity_id == container && found->garrison_unit;
}

std::string LiveSessionView::launch_carrier(const sim::EntityId entity) const {
    if (!battle_frame_.latest) return "unknown";
    const auto instances = battle_frame_.latest->instances();
    const auto find = [&](const sim::EntityId wanted) -> const tactical::TacticalInstance* {
        const auto found = std::lower_bound(instances.begin(), instances.end(), wanted,
            [](const tactical::TacticalInstance& instance, const sim::EntityId id) { return instance.entity_id < id; });
        return found != instances.end() && found->entity_id == wanted ? &*found : nullptr;
    };
    // The craft names its carrier itself; after a loaded save only its team may still do so.
    const auto* launched = find(entity);
    if (const auto* team = squadron_of(entity); team && (!launched || launched->launched_by == 0)) launched = find(team->container);
    const auto* carrier = launched && launched->launched_by != 0 ? find(launched->launched_by) : nullptr;
    const auto name = carrier ? std::string(unit_type_name(carrier->type_id)) : std::string{};
    return name.empty() ? "unknown" : name;
}

namespace {
// The label a composed slot is counted under in the opt-in load detail (--eawr-load-detail).
std::string_view source_label(const battle::ArrivalSource source) {
    switch (source) {
        case battle::ArrivalSource::launch: return "launch";
        case battle::ArrivalSource::purchase: return "purchase";
        case battle::ArrivalSource::reinforcement_pool: return "reinforcement_pool";
        case battle::ArrivalSource::station_spawn: return "station_spawn";
        case battle::ArrivalSource::ability_object: return "ability_object";
        case battle::ArrivalSource::destruction_survivor: return "destruction_survivor";
    }
    return "unknown";
}
} // namespace

void LiveSessionView::add_launch_slot(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const std::string& model, const battle::StartUnit& near,
    const std::optional<battle::LobbyColour>& colour, const tactical::TypeId required_station,
    const bool ability_proxy_owner, const std::string_view source) {
    core::load_profile::slot_composed(source, model);
    constexpr sim::EntityId first_slot_entity = std::numeric_limits<sim::EntityId>::max() / 4U;
    BattleScene::PlacedUnit ship;
    ship.object_id = model;
    ship.position = {to_float(near.state.position.x), to_float(near.state.position.y), to_float(near.state.position.z)};
    ship.yaw_degrees = to_float(near.yaw_degrees);
    ship.live_entity = first_slot_entity + launch_slots_.size();
    ship.launch_slot = true;
    ship.ability_proxy_owner = ability_proxy_owner;
    if (const auto* type = tables_->find(model); type && type->under_construction) {
        ship.construction = true;
        if (auto object = catalog.resolve(type->id, data::Category::game_object); object) {
            const auto paths = animation::model_clip_paths(battle_model_path(object.value(), options_.land),
                *animation::clip_type_index("BUILD"),
                [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); },
                tag_text(object.value(), options_.land ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name"));
            if (!paths.empty()) ship.clip = paths.front();
        }
    }
    if (!model_uses_player_colour(near.state.owner)) ship.team_colour = model_colour(near.state.owner, model);
    else if (colour) ship.team_colour = colour->rgb;
    launch_slots_.push_back({battle::type_id(model), placed_ships_.size(), false, std::nullopt,
                             required_station, near.state.owner, false});
    launch_slot_types_.insert(launch_slots_.back().type);
    placed_ships_.push_back(std::move(ship));
}

void LiveSessionView::prepare_launch_slots(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                           std::optional<battle::ArrivalPlan> selected) {
    if (!start_ || !tables_) return;
    if (!selected) {
        // #4303: a source with a start and tables always selects a plan. Without one no arrival gets a slot.
        godot::UtilityFunctions::printerr("EAWR arrival slots skipped: the battle source selected no arrival plan");
        return;
    }
    arrival_slots_.filesystem = &filesystem;
    arrival_slots_.catalog = &catalog;
    arrival_slots_.plan = std::move(*selected);
    launch_demand_valid_ = false; // plan.rows changes only in this function (assign, erase_if/push_back, plan.add)
    const bool campaign = !options_.land && setup_ && setup_->campaign;
    if (!options_.land && motion()) {
        // The sim's selected owner-tech profiles include hangars on carriers
        // still in reserve. start.launches alone names only the initial force.
        std::map<tactical::TypeId, const units::UnitType*> names;
        for (const auto& type : tables_->units) names.emplace(battle::type_id(type.id), &type);
        std::vector<CampaignWarmType> types;
        for (const auto& player : start_->players) for (const auto& type : tables_->units) {
            const auto buyer = std::find_if(economy_.players.begin(), economy_.players.end(),
                [&](const auto& row) { return row.player == player.player.player_id; });
            const auto* profile = !campaign && buyer != economy_.players.end()
                ? motion()->squadrons.find_spawner_at_tech(battle::type_id(type.id), player.player.player_id, buyer->start_tech)
                : motion()->squadrons.find_spawner(battle::type_id(type.id), player.player.player_id);
            if (!profile) continue;
            CampaignWarmType warm{player.player.player_id, type.id, {}};
            for (const auto& entry : profile->entries) {
                if (entry.starting <= 0) continue;
                const auto named = names.find(entry.squadron);
                if (named == names.end()) {
                    warm.complete = false;
                    continue;
                }
                const auto count = static_cast<std::size_t>(entry.starting);
                if (named->second->members.empty()) warm.hangar.emplace_back(named->second->id, count);
                for (const auto& member : named->second->members) warm.hangar.emplace_back(member.craft, count);
            }
            types.push_back(std::move(warm));
        }
        std::vector<CampaignWarmSeed> seeds;
        const auto seed = [&](const tactical::PlayerId owner, const tactical::TypeId type, const sim::EntityId anchor) {
            const auto* hero = economy_.hero(type);
            const auto found = names.find(hero ? hero->deployed : type);
            if (found != names.end()) seeds.push_back({owner, found->second->id, 1, anchor});
        };
        for (const auto& unit : start_->units) seed(unit.state.owner, unit.state.type_id, unit.state.entity_id);
        const auto carried = [&](auto&& self, const tactical::PlayerId owner,
            const tactical::CarriedObject& object) -> void {
            seed(owner, object.type_id, 0);
            for (const auto& member : object.members) self(self, owner, member);
        };
        if (campaign) for (const auto& reserve : setup_->campaign->reserves) {
            if (reserve.restricted) continue;
            seed(reserve.owner, reserve.type, 0);
            for (const auto& object : reserve.contained) carried(carried, reserve.owner, object);
        }
        auto expanded = campaign_warm_arrivals(seeds, types);
        arrival_slots_.warm_complete = arrival_slots_.warm_complete && expanded.complete;
        if (!expanded.complete) for (const auto& root : seeds)
            note_preload_fallback(root.owner, root.type, expanded.cyclic ? "cyclic_roster"
                : expanded.overflow ? "overflow" : "unknown_roster");
        std::erase_if(arrival_slots_.plan.rows, [](const auto& row) { return row.source == battle::ArrivalSource::launch; });
        for (auto& row : expanded.plan.rows) arrival_slots_.plan.rows.push_back(std::move(row));
    }
    // WSS-54/61: every preparation path needs an owner anchor, even when a teammate
    // owns the shared station and this player fields no starting units.
    std::map<tactical::PlayerId, battle::StartUnit> anchors;
    for (const auto& owner : start_->players) {
        const auto near = std::find_if(start_->units.begin(), start_->units.end(),
            [&](const auto& unit) { return unit.state.owner == owner.player.player_id; });
        battle::StartUnit anchor{};
        if (near != start_->units.end()) anchor = *near;
        else {
            const auto allied = [&](const battle::StartUnit& unit) {
                return std::any_of(start_->players.begin(), start_->players.end(), [&](const auto& player) {
                    return player.player.player_id == unit.state.owner
                        && player.player.team_id == owner.player.team_id;
                });
            };
            auto shared = std::find_if(start_->units.begin(), start_->units.end(), [&](const auto& unit) {
                return allied(unit) && std::any_of(economy_.menus.begin(), economy_.menus.end(), [&](const auto& menu) {
                    return menu.station == unit.state.type_id && menu.faction == owner.player.faction_id;
                });
            });
            if (shared == start_->units.end()) shared = std::find_if(start_->units.begin(), start_->units.end(), allied);
            if (shared != start_->units.end()) anchor = *shared;
        }
        // The anchor supplies a composition pose (origin for an empty start). Its entity
        // can belong to a teammate; ownership and colour always belong to this player.
        anchor.state.owner = owner.player.player_id;
        anchors.emplace(owner.player.player_id, std::move(anchor));
    }
    const auto add_slot = [&](const std::string& model, const battle::StartUnit& near,
                              const std::optional<battle::LobbyColour>& colour,
                              const tactical::TypeId required_station = 0, const bool ability_proxy_owner = false,
                              const battle::ArrivalSource source = battle::ArrivalSource::station_spawn) {
        arrival_slots_.plan.add(near.state.owner, model, 1, ability_proxy_owner
            ? battle::ArrivalSource::ability_object : source, near.state.entity_id);
        add_launch_slot(filesystem, catalog, model, near, colour, required_station, ability_proxy_owner,
            source_label(ability_proxy_owner ? battle::ArrivalSource::ability_object : source));
    };
    // A preview belongs to a selectable reserve type, independently of purchase menus.
    std::set<tactical::TypeId> preview_types;
    const auto add_preview_type = [&](const tactical::TypeId type, const tactical::TypeId deployed) {
        if (!preview_types.insert(type).second) return;
        const auto named = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const units::UnitType& unit) { return battle::type_id(unit.id) == deployed; });
        if (named == tables_->units.end()) return;
        // WR-12/13: private visual clones, never launch slots or live entities.
        const auto add_preview = [&](const std::string& craft, const sim::math::Vec3 offset) {
            BattleScene::PlacedUnit preview;
            preview.object_id = craft;
            preview.live_entity = std::numeric_limits<sim::EntityId>::max() / 8U + placement_clones_.size();
            preview.placement_preview = true;
            preview.launch_slot = true; // hidden until an explicit preview pose
            preview.team_colour = model_colour(player_, craft);
            const auto* footprint = economy_.footprint_of(battle::type_id(craft));
            placement_clones_.push_back({type, placed_ships_.size(), offset, footprint ? footprint->layer_z : sim::math::Fixed{}});
            placed_ships_.push_back(std::move(preview));
        };
        if (named->members.empty()) add_preview(named->id, {});
        for (const auto& member : named->members) add_preview(member.craft, member.offset.value_or(sim::math::Vec3{}));
    };
    if (setup_ && setup_->campaign) {
        for (const auto& reserve : setup_->campaign->reserves) {
            if (reserve.owner == player_ && !reserve.restricted) add_preview_type(reserve.type, reserve.type);
        }
    }
    // WBP-29: one reusable replacement slot per initially placed respawnable object.
    for (const auto& unit : start_->units) {
        if (economy_.pads.replacement(unit.state.type_id) == nullptr) continue;
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const auto& player) { return player.player.player_id == unit.state.owner; });
        add_slot(unit.type, unit, owner != start_->players.end() ? owner->colour : std::optional<battle::LobbyColour>{});
    }
    // Ordinary rows retain their preload order and count. Compact large-launch
    // contributions warm a bounded pool; live demand realizes the remaining slots.
    const std::size_t warm_launches = options_.warm_launches;
    std::set<std::pair<tactical::PlayerId, std::string>> campaign_recipes;
    for (const auto& demand : arrival_slots_.plan.rows) {
        if (demand.source != battle::ArrivalSource::launch) continue;
        const auto spawner = std::find_if(start_->units.begin(), start_->units.end(),
            [&](const auto& unit) { return unit.state.entity_id == demand.anchor; });

        // Preserve skirmish's established warm prefix when the device probe is
        // unavailable. Admission fills the remainder without shrinking that pool.
        const bool recipe_only = campaign;
        if (recipe_only && !campaign_recipes.emplace(demand.owner, demand.type).second) continue;
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const auto& player) { return player.player.player_id == demand.owner; });
        // A plan row can name an owner that is not a lobby player (a restored battle, a mod roster): no anchor, no slots.
        const auto fallback_anchor = anchors.find(demand.owner);
        if (spawner == start_->units.end() && fallback_anchor == anchors.end()) continue;
        auto anchor = spawner != start_->units.end() ? *spawner : fallback_anchor->second;
        anchor.state.owner = demand.owner;
        const auto count = recipe_only ? std::size_t{1} : std::min(demand.simultaneous_maximum, warm_launches);
        for (std::size_t index = 0; index < count; ++index)
            add_launch_slot(filesystem, catalog, demand.type, anchor,
                owner != start_->players.end() ? owner->colour : std::optional<battle::LobbyColour>{}, 0, false,
                source_label(demand.source));
    }
    // PU-10/SAE-03: purchased units enter after tick zero, so both human and AI players get slots
    // composed with the start: per available unit of its faction's menus, as many as fit its
    // population cap, at most purchase_slots_per_type (space-purchasing PU-G25). Each slot is the
    // unit's model, or for a squadron each craft's. A dead
    // unit's slot is reused (release_dead_slots), so the count bounds what stands at once, not how
    // many were ever bought.
    const std::uint32_t purchase_slots_per_type = options_.purchase_slots;
    // WBP-13/18: UC and final types occupy a live slot immediately. Bound the reserved slots
    // by map pads offering that type, rather than reinforcement population or purchase queues.
    for (const auto& builder : start_->players) {
        if (!builder.lobby) continue;
        const auto& anchor = anchors.at(builder.player.player_id);
        std::map<tactical::TypeId, std::size_t> slots;
        for (const auto& menu : economy_.menus) {
            if (menu.faction != builder.player.faction_id || economy_.pads.point(menu.station) == nullptr) continue;
            const auto count = std::count_if(start_->units.begin(), start_->units.end(),
                [&](const battle::StartUnit& unit) { return unit.state.type_id == menu.station; });
            for (const auto& option : menu.options) {
                const auto* child = economy_.pads.child(option.type);
                if (!option.available || child == nullptr) continue;
                slots[child->type] += static_cast<std::size_t>(count);
                slots[child->constructed] += static_cast<std::size_t>(count);
            }
        }
        for (const auto& [type, count] : slots) {
            const auto named = std::find_if(tables_->units.begin(), tables_->units.end(),
                [&](const units::UnitType& unit) { return battle::type_id(unit.id) == type; });
            if (named == tables_->units.end()) continue;
            for (std::size_t index = 0; index < count; ++index) add_slot(named->id, anchor, builder.colour);
        }
    }
    for (const tactical::EconomyPlayer& buyer : economy_.players) {
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const battle::StartPlayer& player) { return player.player.player_id == buyer.player; });
        if (owner == start_->players.end()) continue;
        const auto& anchor = anchors.at(buyer.player);
        std::vector<tactical::TypeId> seen;
        std::vector<tactical::TypeId> station_slots;
        for (const tactical::StationMenu& menu : economy_.menus) {
            if (menu.faction != owner->player.faction_id) continue;
            // WPR-52: station replacements use the same preloaded-slot path as arrivals.
            if (menu.next_level != 0 && std::find(station_slots.begin(), station_slots.end(), menu.next_level) == station_slots.end()) {
                station_slots.push_back(menu.next_level);
                const auto next = std::find_if(tables_->units.begin(), tables_->units.end(),
                    [&](const units::UnitType& type) { return battle::type_id(type.id) == menu.next_level; });
                if (next != tables_->units.end()) {
                    add_slot(next->id, anchor, owner->colour);
                    // WPR-52/SK-23: the replacement's larger hangar can launch craft absent
                    // from the initial station. Preload its authored simultaneous complement.
                    if (next->spawner) for (const auto& entry : next->spawner->starting) {
                        const auto* squadron = tables_->find(entry.squadron);
                        if (squadron == nullptr || entry.count <= 0
                            || (!(setup_ && setup_->campaign) && entry.count > 64)) continue;
                        for (std::int32_t index = 0; index < entry.count; ++index) {
                            for (const auto& member : squadron->members) add_slot(member.craft, anchor, owner->colour, menu.next_level);
                        }
                    }
                }
            }
            for (const tactical::BuildOption& option : menu.options) {
                if (!option.available || option.kind != tactical::BuildKind::unit) continue;
                if (std::find(seen.begin(), seen.end(), option.type) != seen.end()) continue;
                seen.push_back(option.type);
                // WHE-49/50: companies retain their purchase identity, while their
                // preview and arrival slots use the deployed hull or squadron.
                const auto* hero = economy_.hero(option.type);
                const auto deployed = hero ? hero->deployed : option.type;
                const auto named = std::find_if(tables_->units.begin(), tables_->units.end(),
                    [&](const units::UnitType& type) { return battle::type_id(type.id) == deployed; });
                if (named == tables_->units.end()) continue;
                if (buyer.player == player_) add_preview_type(option.type, deployed);
                const std::uint32_t fits = option.population == 0 ? purchase_slots_per_type : buyer.population_cap / option.population;
                for (std::uint32_t index = 0; index < std::min(fits, purchase_slots_per_type); ++index) {
                    if (named->members.empty()) add_slot(named->id, anchor, owner->colour, 0, false, battle::ArrivalSource::purchase);
                    for (const units::SquadronMember& member : named->members)
                        add_slot(member.craft, anchor, owner->colour, 0, false, battle::ArrivalSource::purchase);
                }
            }
        }
    }
    // Compose one recipe per reserve type first. After initial GPU composition,
    // warm_campaign_slots admits the remaining hull/clone pairs at the load gate.
    if (setup_ && setup_->campaign) {
        std::set<std::pair<tactical::PlayerId, std::string>> warmed;
        for (const auto& demand : arrival_slots_.plan.rows) {
            if (demand.source != battle::ArrivalSource::reinforcement_pool
                && demand.source != battle::ArrivalSource::station_spawn) continue;
            if (demand.source == battle::ArrivalSource::reinforcement_pool
                && !warmed.emplace(demand.owner, demand.type).second) continue;
            battle::StartUnit anchor;
            const auto near = std::find_if(start_->units.begin(), start_->units.end(),
                [&](const auto& unit) { return unit.state.entity_id == demand.anchor; });
            if (near != start_->units.end()) anchor = *near;
            anchor.state.owner = demand.owner;
            const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
                [&](const auto& player) { return player.player.player_id == demand.owner; });
            const auto count = demand.source == battle::ArrivalSource::reinforcement_pool
                ? std::size_t{1} : demand.simultaneous_maximum;
            for (std::size_t index = 0; index < count; ++index)
                add_launch_slot(filesystem, catalog, demand.type, anchor,
                    owner != start_->players.end() ? owner->colour : std::optional<battle::LobbyColour>{}, 0, false,
                    source_label(demand.source));
        }
    }
    // WAB-71/75: ability-created units already reach the snapshot. Reserve reusable visual
    // owners too, including proxy-only models, so their ordinary fog/pose/emitter path runs.
    std::set<std::string> ability_objects;
    for (const auto& type : tables_->units) {
        for (const auto* buzz : {&type.buzz_droids, &type.team_buzz_droids}) {
            if (*buzz && !(*buzz)->object_type.empty()) ability_objects.insert((*buzz)->object_type);
        }
    }
    for (const auto& owner : start_->players) {
        const auto& anchor = anchors.at(owner.player.player_id);
        for (const auto& object : ability_objects) {
            std::size_t holders = 0;
            const auto holds = [&](const std::string& id) {
                const auto* type = tables_->find(id);
                if (!type) return false;
                return (type->buzz_droids && type->buzz_droids->object_type == object)
                    || (type->team_buzz_droids && type->team_buzz_droids->object_type == object);
            };
            for (const auto& unit : start_->units) {
                if (unit.state.owner == owner.player.player_id && holds(unit.type)
                    && economy_.pads.replacement(unit.state.type_id) == nullptr) ++holders;
            }
            // Include purchased and hangar-spawned holders whose slots were prepared above.
            const auto existing_slots = launch_slots_.size();
            for (std::size_t index = 0; index < existing_slots; ++index) {
                const auto& slot = launch_slots_[index];
                if (slot.station_owner == owner.player.player_id && holds(placed_ships_[slot.ship].object_id)) ++holders;
            }
            for (std::size_t index = 0; index < holders; ++index) add_slot(object, anchor, owner.colour, 0, true);
        }
    }
    prepare_survivor_slots(filesystem, catalog);
    // #458: each slot's death clone, set up like a start unit's (the clones used to be planned
    // for the start units only, so a craft launched after tick zero died without one). The
    // clone's clip variant is drawn from the slot's own entity, as the craft's ID is not known
    // until it launches.
    arrival_slots_.purchases.clear();
    for (const auto& demand : arrival_slots_.plan.rows) if (demand.source == battle::ArrivalSource::purchase)
        arrival_slots_.purchases.emplace(demand.owner, battle::type_id(demand.type));
    for (LaunchSlot& slot : launch_slots_) {
        if (auto clone = prepare_death_clone(filesystem, catalog, slot.ship, placed_ships_[slot.ship].live_entity)) {
            slot.clone = launch_clones_.size();
            launch_clones_.push_back(std::move(*clone));
        }
    }
}

void LiveSessionView::prepare_survivor_slots(const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    survivor_demand_.clear();
    if (options_.land || !combat() || !setup_) return;
    std::map<tactical::TypeId, std::string> names;
    for (const auto& type : tables_->units) names.emplace(battle::type_id(type.id), type.id);
    std::vector<SurvivorWarmType> types;
    for (const auto& source : combat()->profiles) {
        if (!source.destruction_survivors || !names.contains(source.type_id)) continue;
        const auto& profile = *source.destruction_survivors;
        SurvivorWarmType type{names.at(source.type_id), profile.minimum, profile.maximum, {}, profile.ejection};
        for (const auto& choice : profile.choices) {
            if (choice.type == 0 || choice.weight.raw() <= 0) continue;
            SurvivorWarmChoice target{choice.affiliations, {}};
            if (choice.company) {
                for (const auto member : choice.members) if (names.contains(member)) target.bodies.push_back(names.at(member));
            } else if (names.contains(choice.type)) target.bodies.push_back(names.at(choice.type));
            if (!target.bodies.empty()) type.choices.push_back(std::move(target));
        }
        types.push_back(std::move(type));
    }
    std::vector<SurvivorWarmPlayer> players;
    for (const auto& player : setup_->players) players.push_back({player.player_id, player.faction_id});
    std::vector<SurvivorWarmSeed> seeds;
    for (const auto& unit : start_->units) seeds.push_back({unit.state.owner, unit.type, 1, unit.state.entity_id});
    for (const auto& slot : launch_slots_) seeds.push_back({slot.station_owner, placed_ships_[slot.ship].object_id, 1, 0});
    auto expanded = plan_survivor_warm(players, types, seeds, options_.warm_launches);
    for (const auto& key : expanded.admitted) survivor_demand_.emplace(key.first, battle::type_id(key.second));
    for (const auto& demand : expanded.plan.rows) {
        if (demand.simultaneous_maximum == 0) continue;
        battle::StartUnit anchor;
        if (const auto near = std::find_if(start_->units.begin(), start_->units.end(),
            [&](const auto& unit) { return unit.state.entity_id == demand.anchor; }); near != start_->units.end()) anchor = *near;
        anchor.state.owner = demand.owner;
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const auto& player) { return player.player.player_id == demand.owner; });
        const auto existing = static_cast<std::size_t>(std::count_if(launch_slots_.begin(), launch_slots_.end(), [&](const auto& slot) {
            return slot.station_owner == demand.owner && slot.required_station == 0
                && placed_ships_[slot.ship].object_id == demand.type;
        }));
        for (auto count = existing; count < demand.simultaneous_maximum; ++count)
            add_launch_slot(filesystem, catalog, demand.type, anchor,
                owner != start_->players.end() ? owner->colour : std::optional<battle::LobbyColour>{}, 0, false,
                source_label(demand.source));
        arrival_slots_.plan.rows.push_back(demand);
    }
}

void LiveSessionView::note_preload_fallback(const tactical::PlayerId owner, const std::string& type,
    const std::string_view reason, const std::string_view carrier) {
    arrival_slots_.warm_complete = false;
    if (!arrival_slots_.warm_fallbacks.emplace(std::pair{owner, type}, reason).second) return;
    const auto message = "EAWR hangar preload fallback: reason=" + std::string(reason)
        + " owner=" + std::to_string(owner) + " roster=" + type
        + (carrier.empty() ? std::string{} : " carrier=" + std::string(carrier));
    godot::UtilityFunctions::printerr(godot::String(message.c_str()));
}

// Projectile pools append model slots to the population on their own. Every path that numbers a new slot takes them over
// first, so that the next index of placed_ships_ is the next slot of the population.
void LiveSessionView::adopt_composed_slots(const std::span<const BattleScene::PlacedUnit> composed) {
    if (composed.size() <= placed_ships_.size()) return;
    const auto added = composed.subspan(placed_ships_.size());
    placed_ships_.insert(placed_ships_.end(), added.begin(), added.end());
}

bool LiveSessionView::warm_campaign_slots(BattleScene& population, GodotRenderer& renderer) {
    if (options_.land || !start_ || !arrival_slots_.filesystem || !arrival_slots_.catalog) return true;
    FrameTimer load_timer(&arrival_slots_.warm_ms);
    using Key = std::pair<tactical::PlayerId, std::string>;
    try {
        // Other loading owners may already have appended model pools. Adopt
        // their placements before deriving any new hull/clone indices.
        adopt_composed_slots(population.placed_units());
        std::map<Key, ReserveWarmCost> indexed;
        std::map<Key, std::size_t> recipes;
        // Only reusable owner/type slots count: previews and station-gated copies
        // cannot serve an ordinary launch.
        for (std::size_t index = 0; index < launch_slots_.size(); ++index) {
            const auto& slot = launch_slots_[index];
            if (slot.required_station != 0) continue;
            const Key key{slot.station_owner, placed_ships_[slot.ship].object_id};
            auto [found, inserted] = indexed.try_emplace(key);
            auto& cost = found->second;
            ++cost.existing;
            if (!inserted) continue;
            recipes.emplace(key, index);
            cost.owner = key.first;
            cost.type = key.second;
            cost.instance_bytes = population.live_copy_bytes(renderer, slot.ship);
            if (!population.live_ship_drawn(slot.ship)) {
                cost.instance_bytes.reset();
                note_preload_fallback(key.first, key.second, "unknown_recipe");
            }
            if (slot.clone && cost.instance_bytes) {
                const auto clone = population.live_copy_bytes(renderer, launch_clones_[*slot.clone].ship);
                if (!clone || *clone > std::numeric_limits<std::uint64_t>::max() - *cost.instance_bytes)
                    cost.instance_bytes.reset();
                else *cost.instance_bytes += *clone;
            }
        }
        std::vector<ReserveWarmCost> costs;
        for (const auto& [key, cost] : indexed) { static_cast<void>(key); costs.push_back(cost); }
        // Loading-only probe; never add a RenderingServer getter to a frame.
        const auto memory = GodotRenderer::gpu_memory();
        const auto device = memory.budget.device_bytes;
        const auto limit = usable_device_budget_bytes(device) + memory.budget.overflow_bytes;
        const auto accounted = memory.budget.other_bytes > std::numeric_limits<std::uint64_t>::max() - memory.budget.resident_bytes
            ? std::numeric_limits<std::uint64_t>::max() : memory.budget.other_bytes + memory.budget.resident_bytes;
        const auto used = std::max(memory.device_total, accounted);
        const bool budget_off = memory.budget.source == "off";
        const bool probe_available = memory.budget.constrained && device != 0;
        if (!budget_off && !probe_available) for (auto& cost : costs) cost.instance_bytes.reset();
        const ReserveWarmBudget budget{!budget_off, limit > used ? limit - used : 0};
        const auto plan = plan_reserve_warm(arrival_slots_.plan.rows, costs, budget, true);
        arrival_slots_.warm_probe_available = probe_available;
        arrival_slots_.warm_budget_off = budget_off;
        arrival_slots_.warm_available_bytes = budget.available_bytes;
        arrival_slots_.warm_estimated_bytes = plan.additional_bytes;
        if (!plan.valid) {
            for (const auto& row : arrival_slots_.plan.rows) note_preload_fallback(row.owner, row.type, "overflow");
            return true;
        }
        for (const auto& row : plan.rows) {
            arrival_slots_.warm_requested += row.requested;
            const auto existing = indexed.find({row.owner, row.type});
            if (row.admitted < row.requested)
                note_preload_fallback(row.owner, row.type, row.estimated ? "budget" : "unknown_budget_or_recipe");
            if (existing == indexed.end()) continue;
            arrival_slots_.warm_admitted += std::min(row.requested, existing->second.existing);
            const auto recipe = launch_slots_[recipes.at({row.owner, row.type})];
            // One pair at a time bounds failure recovery. All throwing metadata work
            // precedes the renderer transaction. Successful hulls survive clone refusal
            // as hidden unused placements; no slot refers to a partial pair.
            for (std::size_t count = existing->second.existing; count < row.admitted; ++count) {
                const auto first = placed_ships_.size();
                if (first >= std::numeric_limits<sim::EntityId>::max() / 4U) {
                    note_preload_fallback(row.owner, row.type, "overflow");
                    break;
                }
                auto hull = placed_ships_[recipe.ship];
                hull.live_entity = std::numeric_limits<sim::EntityId>::max() / 2U + first;
                std::optional<DeathClone> clone;
                std::optional<BattleScene::PlacedUnit> wreck;
                if (recipe.clone) {
                    clone = launch_clones_[*recipe.clone];
                    wreck = placed_ships_[clone->ship];
                    wreck->live_entity = std::numeric_limits<sim::EntityId>::max() - hull.live_entity;
                    clone->ship = first + 1;
                }
                space::reserve_geometric(placed_ships_, first + (wreck ? 2U : 1U));
                space::reserve_geometric(launch_slots_, launch_slots_.size() + 1);
                space::reserve_geometric(launch_clones_, launch_clones_.size() + (clone ? 1U : 0U));
                const auto appended = population.append_model_proxies(renderer, recipe.ship, std::span(&hull, 1));
                if (appended.outcome != GodotRenderer::ProxyOutcome::reserved) {
                    note_preload_fallback(row.owner, row.type, appended.outcome == GodotRenderer::ProxyOutcome::allocation_failed
                        ? "out_of_memory" : appended.outcome == GodotRenderer::ProxyOutcome::refused_budget ? "budget" : "unknown_recipe");
                    break;
                }
                arrival_slots_.warm_resident_bytes += appended.bytes;
                placed_ships_.push_back(std::move(hull));
                if (wreck) {
                    const auto added = population.append_model_proxies(renderer, launch_clones_[*recipe.clone].ship,
                        std::span(&*wreck, 1));
                    if (added.outcome != GodotRenderer::ProxyOutcome::reserved) {
                        note_preload_fallback(row.owner, row.type, added.outcome == GodotRenderer::ProxyOutcome::allocation_failed
                            ? "out_of_memory" : added.outcome == GodotRenderer::ProxyOutcome::refused_budget ? "budget" : "unknown_clone_recipe");
                        break;
                    }
                    arrival_slots_.warm_resident_bytes += added.bytes;
                    placed_ships_.push_back(std::move(*wreck));
                }
                auto slot = recipe;
                slot.ship = first;
                slot.bound = slot.shadow_bound = false;
                slot.clone.reset();
                if (clone) {
                    slot.clone = launch_clones_.size();
                    launch_clones_.push_back(std::move(*clone));
                }
                launch_slots_.push_back(slot);
                ++arrival_slots_.warm_admitted;
            }
        }
    } catch (const std::bad_alloc&) {
        // Each committed append already has its placement metadata. A failure in
        // subsequent staging leaves previous pairs usable and never cancels Begin.
        arrival_slots_.warm_complete = false;
        if (!std::exchange(arrival_slots_.warm_out_of_memory, true))
            godot::UtilityFunctions::printerr("EAWR hangar preload fallback: reason=out_of_memory roster=remaining_plan");
    }
    return true;
}

void LiveSessionView::warm_live_rosters(BattleScene& population, GodotRenderer& renderer,
                                         const tactical::TacticalSnapshot& snapshot) {
    if (options_.land || !motion() || !tables_ || !start_ || !arrival_slots_.filesystem || !arrival_slots_.catalog) return;
    try {
        std::map<tactical::TypeId, const units::UnitType*> names;
        for (const auto& type : tables_->units) names.emplace(battle::type_id(type.id), &type);
        std::map<tactical::PlayerId, std::uint32_t> tech;
        for (const auto& economy : snapshot.economy()) tech.emplace(economy.player, economy.tech_level);
        std::map<std::pair<tactical::PlayerId, tactical::TypeId>, std::size_t> carriers;
        for (const auto& instance : snapshot.instances()) {
            const auto found = names.find(instance.type_id);
            if (found == names.end()) continue;
            if (motion()->squadrons.tech_spawners.contains(instance.type_id)
                || motion()->squadrons.find_spawner(instance.type_id, instance.owner))
                ++carriers[{instance.owner, instance.type_id}];
        }
        std::vector<CampaignWarmType> types;
        std::vector<CampaignWarmSeed> seeds;
        for (const auto& [key, count] : carriers) {
            const auto named = names.at(key.second);
            CampaignWarmType warm{key.first, named->id, {}};
            const auto craft_of = [&](const tactical::SpawnerProfile& profile) {
                RosterCraft craft;
                for (const auto& entry : profile.entries) {
                    if (entry.starting <= 0) continue;
                    const auto squadron = names.find(entry.squadron);
                    if (squadron == names.end()) { warm.complete = false; continue; }
                    const auto starting = static_cast<std::size_t>(entry.starting);
                    if (squadron->second->members.empty()) craft.emplace_back(squadron->second->id, starting);
                    for (const auto& member : squadron->second->members) craft.emplace_back(member.craft, starting);
                }
                return craft;
            };
            std::vector<RosterCraft> tiers;
            if (const auto found = motion()->squadrons.tech_spawners.find(key.second);
                found != motion()->squadrons.tech_spawners.end()) {
                // The last entry is the invalid tech.
                for (std::size_t tier = 0; tier + 1U < found->second.size(); ++tier) tiers.push_back(craft_of(found->second[tier]));
            } else if (const auto* profile = motion()->squadrons.find_spawner(key.second, key.first)) {
                tiers.push_back(craft_of(*profile));
            }
            warm.hangar = largest_roster_up_to(tiers, tech.contains(key.first) ? tech.at(key.first) : 0U);
            types.push_back(std::move(warm));
            seeds.push_back({key.first, named->id, count, 0});
        }
        const auto expanded = campaign_warm_arrivals(seeds, types);
        arrival_slots_.warm_complete = arrival_slots_.warm_complete && expanded.complete;
        std::map<std::pair<tactical::PlayerId, std::string>, std::size_t> alive;
        for (const auto& instance : snapshot.instances()) {
            const auto found = names.find(instance.type_id);
            if (found != names.end()) ++alive[{instance.owner, found->second->id}];
        }
        const auto delta = restored_roster_delta(arrival_slots_.plan,
            with_alive_demand(arrival_slots_.plan, expanded.plan, alive));
        for (const auto& row : delta.additions)
            arrival_slots_.plan.add(row.owner, row.type, row.simultaneous_maximum, battle::ArrivalSource::launch, 0);
        const auto& fresh = delta.fresh;
        launch_demand_valid_ = false;
        // A type with no recipe yet reads its model once here, in the loading frame, instead of at its first launch.
        for (const auto& key : fresh) {
            const bool recipe = std::any_of(launch_slots_.begin(), launch_slots_.end(), [&](const auto& slot) {
                return slot.required_station == 0 && slot.station_owner == key.first
                    && placed_ships_[slot.ship].object_id == key.second;
            });
            if (recipe) continue;
            struct RecipeRead final {
                bool& flag;
                explicit RecipeRead(bool& value) : flag(value) { flag = true; }
                ~RecipeRead() { flag = false; }
            } reading{warm_recipe_read_};
            static_cast<void>(grow_launch_slot(0, battle::type_id(key.second), key.first));
        }
        arrival_slots_.warm_requested = arrival_slots_.warm_admitted = 0;
        static_cast<void>(warm_campaign_slots(population, renderer));
    } catch (const std::bad_alloc&) {
        arrival_slots_.warm_complete = false;
    }
}

void LiveSessionView::register_squadron(const tactical::Squadron& squadron, const std::uint64_t tick) {
    // WHE-SQ-02: the solo fighter's self-represented flight group remains one ordinary visible
    // unit, retaining its shield bar, selection and hero portrait.
    if (squadron.members.size() == 1 && squadron.members.front() == squadron.container) return;
    auto [entry, inserted] = squadrons_.try_emplace(squadron.container, squadron);
    if (!inserted) {
        // WHE-63: a retained team can gain replacement craft. Frames read both
        // snapshot ends; never restore an older roster on the next drawn frame.
        if (entry->second.members == squadron.members
            || (battle_frame_.latest && tick < battle_frame_.latest->completed_tick())) return;
        for (const auto member : entry->second.members) {
            const auto owner = squadron_of_.find(member);
            if (owner != squadron_of_.end() && owner->second == squadron.container) squadron_of_.erase(owner);
        }
        entry->second = squadron;
    }
    squadron_seen_.emplace(squadron.container, tick);
    squadron_members_[squadron.container] = squadron.members;
    for (const sim::EntityId member : squadron.members) squadron_of_[member] = squadron.container;
}

void LiveSessionView::release_dead_slots(const std::shared_ptr<const tactical::TacticalSnapshot>& latest) {
    const auto cloned = [&](const sim::EntityId entity) {
        const auto is = [&](const ActiveClone& clone) { return clone.unit == entity; };
        return std::any_of(active_clones_.begin(), active_clones_.end(), is)
            || std::any_of(retiring_clones_.begin(), retiring_clones_.end(), is);
    };
    slot_index_.sync(launch_slots_);
    slot_release_.release(latest, launched_ship_of_entity_, cloned, [&](const sim::EntityId entity, const std::size_t ship) {
        // The physical slot returns now, also for a terminally retired source. The shadow pool keeps that
        // slot reserved for the session (the seed identity, #4218); every other unit frees both at once. The
        // identity entry stays (not held): a spin-away craft leaves the snapshot and rebinds every frame, and
        // the rebind then updates the entry in place, with no node allocation.
        if (const auto slot = slot_index_.of_ship(ship)) launch_slots_[*slot].bound = false;
        if (!terminal_source_leases_.contains(entity)) {
            if (const auto identity = slot_identity_of_entity_.find(entity);
                identity != slot_identity_of_entity_.end() && identity->second.held) {
                if (const auto slot = slot_index_.of_ship(identity->second.ship)) launch_slots_[*slot].shadow_bound = false;
                --shadow_held_;
                identity->second.held = false;
            }
        }
        death_clones_.erase(entity);
        ++slots_released_;
    });
}

// #4218: pick the slot this unit binds and the slot its particle seeds and idle start come from. The shadow pool
// allocates exactly as the reservation policy did (the first free slot of the type and owner, terminal sources held
// for the session), so a real slot reused early still draws the seeds of the slot that policy would have bound.
// What is drawn follows the shadow pick, which is the slot BASE binds: when the shadow and the real slot differ in
// drawn state, the unit binds the shadow slot itself (no early reuse for it, counted in identity_undrawn_). Two
// undrawn slots draw nothing either way (counted in identity_both_undrawn_). When the shadow pool has no free slot,
// or the shadow slot is still bound, the real slot stands in (counted in identity_fallbacks_); none of this
// happens without early reuse. The returned slot is the one to bind. The map keeps one integer entry per launched
// entity for the session; a unit that rebinds updates its entry in place.
LiveSessionView::LaunchSlot& LiveSessionView::bind_slot_identity(const sim::EntityId entity, LaunchSlot& real,
    const tactical::TypeId type, const tactical::PlayerId owner) {
    const auto drawn = [&](const std::size_t ship) {
        return !arrival_slots_.population || arrival_slots_.population->live_ship_drawn(ship);
    };
    auto known = slot_identity_of_entity_.find(entity);
    if (known != slot_identity_of_entity_.end() && known->second.held) {
        // A terminal source keeps its reserved shadow slot; it never takes a second one.
        if (arrival_slots_.population) arrival_slots_.population->bind_live_identity(real.ship, known->second.ship);
        return real;
    }
    LaunchSlot* shadow = nullptr;
    slot_index_.sync(launch_slots_);
    for (const auto index : slot_index_.of_kind(type, owner)) {
        LaunchSlot& slot = launch_slots_[index];
        if (slot.shadow_bound || slot.required_station != 0) continue;
        shadow = &slot;
        break;
    }
    LaunchSlot* home = &real;
    live_session::SlotIdentity identity{real.ship, false};
    if (shadow) {
        const bool shadow_drawn = drawn(shadow->ship), mismatch = shadow_drawn != drawn(real.ship);
        if (mismatch && (real.bound || shadow->bound)) {
            ++identity_fallbacks_;  // a taken slot cannot be swapped for the shadow slot
        } else {
            if (mismatch) {
                home = shadow;
                ++identity_undrawn_;
            } else if (!shadow_drawn) {
                ++identity_both_undrawn_;
            }
            shadow->shadow_bound = true;
            identity = {shadow->ship, true};
            ++shadow_held_;
        }
    } else {
        ++identity_fallbacks_;
    }
    slot_identity_of_entity_[entity] = identity;  // in place when the unit rebinds
    shadow_peak_ = std::max(shadow_peak_, shadow_held_);
    if (arrival_slots_.population) arrival_slots_.population->bind_live_identity(home->ship, identity.ship);
    return *home;
}

// Whether grow_launch_slot's `launch` test holds: some `launch` row of the plan for this owner whose type CRC equals
// `type`. The set holds the same CRC TypeIds the original any_of compared, so a CRC collision matches exactly as before.
bool LiveSessionView::launch_demanded(const tactical::PlayerId owner, const tactical::TypeId type) {
    if (!launch_demand_valid_) {
        launch_demand_.clear();
        for (const auto& row : arrival_slots_.plan.rows) {
            if (row.source == battle::ArrivalSource::launch) launch_demand_.emplace(row.owner, battle::type_id(row.type));
        }
        launch_demand_valid_ = true;
    }
    return launch_demand_.contains({owner, type});
}

// A squadron type with members never gets a slot (grow_launch_slot returns before add_launch_slot for it); when no slot
// of that type exists either, the slot scan in ship_of finds nothing.
bool LiveSessionView::container_without_slot(const tactical::TypeId type) const {
    if (launch_slot_types_.contains(type)) return false;
    const auto named = presentation_types_.find(type);
    return named != presentation_types_.end() && named->second->kind == units::UnitKind::squadron && !named->second->members.empty();
}

// Opt-in load detail: the type of a unit that first got a drawn ship (initial units are noted by their battle source).
void LiveSessionView::note_spawned(const tactical::TypeId type) const {
    if (!core::load_profile::census) return;
    if (const auto named = presentation_types_.find(type); named != presentation_types_.end())
        core::load_profile::unit_spawned(named->second->id);
}

// #8799: godot.log lines for a live unit the view cannot draw (throttled by UndrawnLiveLog). A player's run writes no report,
// so these are the only trace of a unit the simulation holds without a model slot.
void LiveSessionView::note_slotless(const sim::EntityId entity, const tactical::TypeId type, const tactical::PlayerId owner) {
    if (undrawn_elsewhere_.drawn(entity, type)) return;
    const auto named = presentation_types_.find(type);
    const auto object = land_object_names_.find(type);
    const std::string name = named != presentation_types_.end() ? named->second->id
        : object != land_object_names_.end() ? object->second : "type " + std::to_string(type);
    note_undrawn(name, UndrawnRow::no_slot, entity, arrival_slots_.failed.contains({owner, type}) ? arrival_slots_.failure : std::string());
}

void LiveSessionView::note_growth_failed(const std::string& type_name, const sim::EntityId entity) {
    note_undrawn(type_name, UndrawnRow::slot_growth_failed, entity, arrival_slots_.failure);
}

void LiveSessionView::note_undrawn(const std::string& type_name, const UndrawnRow row, const sim::EntityId entity,
    const std::string& detail) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (const auto line = undrawn_log_.note("unit", row, type_name, entity, detail, now))
        godot::UtilityFunctions::print(godot::String::utf8(line->c_str()));
}

// A unit never takes a projectile pool's slot, whose model it would be drawn with. The view's and the population's
// indices agree (adopt_composed_slots); this is checked where a unit takes a slot.
bool LiveSessionView::takes_projectile_slot(const std::size_t ship) const {
    if (!arrival_slots_.population) return false;
    const auto composed = arrival_slots_.population->placed_units();
    if (ship >= composed.size() || !composed[ship].projectile_slot) return false;
    const auto message = "EAWR live slot refused: slot=" + std::to_string(ship) + " is a projectile's";
    godot::UtilityFunctions::printerr(godot::String(message.c_str()));
    return true;
}

std::optional<std::size_t> LiveSessionView::ship_of(const sim::EntityId entity, const tactical::TypeId type,
                                                const tactical::PlayerId owner) {
    const auto drawn = [&](const std::size_t ship) -> std::optional<std::size_t> {
        const auto missing = std::lower_bound(arrival_slots_.undrawn.begin(), arrival_slots_.undrawn.end(), entity);
        if (missing != arrival_slots_.undrawn.end() && *missing == entity) arrival_slots_.undrawn.erase(missing);
        if (const auto missed = slotless_hits_.find({owner, type}); missed != slotless_hits_.end()) {
            missed->second.erase(entity);
            if (missed->second.empty()) slotless_hits_.erase(missed);
        }
        return ship;
    };
    if (const auto found = ship_of_entity_.find(entity); found != ship_of_entity_.end()) return drawn(found->second);
    if (const auto found = launched_ship_of_entity_.find(entity); found != launched_ship_of_entity_.end()) return drawn(found->second);
    if (container_without_slot(type)) {
        // The original path from here: the scan finds no slot, grow_launch_slot returns nullopt before any write (a
        // container), `container` skips the undrawn insert; the one write left is the slotless note.
        slotless_hits_[{owner, type}].insert(entity);
        return std::nullopt;
    }
    slot_index_.sync(launch_slots_);
    // of_kind holds until the next sync, which is after this loop returns (bind_slot_identity adds no slot).
    for (const auto index : slot_index_.of_kind(type, owner)) {
        LaunchSlot& candidate = launch_slots_[index];
        // The model and its death clone were composed with this owner's lobby colour.
        if (candidate.bound || candidate.required_station != 0) continue;
        if (takes_projectile_slot(candidate.ship)) continue;
        LaunchSlot& slot = bind_slot_identity(entity, candidate, type, owner);  // the candidate, or the shadow slot
        if (slot.clone) {
            if (!arrival_slots_.population || !arrival_slots_.renderer) {
                arrival_slots_.failure = "cannot bind a clone slot outside frame composition";
                return std::nullopt;
            }
            arrival_slots_.population->restore_live_ship(*arrival_slots_.renderer, launch_clones_[*slot.clone].ship);
        }
        slot.bound = true;
        launched_ship_of_entity_.emplace(entity, slot.ship);
        slot_release_.bound(entity);
        bind_debris(entity, slot.ship);
        note_spawned(type);
        real_peak_ = std::max(real_peak_, launched_ship_of_entity_.size());
        if (slot.clone) death_clones_.emplace(entity, launch_clones_[*slot.clone]);
        return drawn(slot.ship);
    }
    // #10181: its model is being built over frames; it is drawn when that is done, not built again in this frame.
    if (model_pending(owner, type)) return std::nullopt;
    if (const auto ship = grow_launch_slot(entity, type, owner)) {
        auto& slot = launch_slots_.back();
        slot.bound = true;
        launched_ship_of_entity_.emplace(entity, *ship);
        slot_release_.bound(entity);
        bind_debris(entity, *ship);
        note_spawned(type);
        bind_slot_identity(entity, slot, type, owner);
        real_peak_ = std::max(real_peak_, launched_ship_of_entity_.size());
        if (slot.clone) death_clones_.emplace(entity, launch_clones_[*slot.clone]);
        return drawn(*ship);
    }
    const auto named = presentation_types_.find(type);
    const bool container = named != presentation_types_.end()
        && named->second->kind == units::UnitKind::squadron && !named->second->members.empty();
    if (!container) {
        const auto missing = std::lower_bound(arrival_slots_.undrawn.begin(), arrival_slots_.undrawn.end(), entity);
        if (missing == arrival_slots_.undrawn.end() || *missing != entity) arrival_slots_.undrawn.insert(missing, entity);
    }
    // #3957: never silent. A live unit with no slot is simulated but not drawn; note each such entity
    // once by owner and type (allocates on its first sighting only, not per call or frame) for the report.
    slotless_hits_[{owner, type}].insert(entity);
    // #8799: and one godot.log line per type (plus a count now and then): the report is not written in a player's run.
    if (!container) note_slotless(entity, type, owner);
    return std::nullopt;
}

// LC-51: the transport variant is a company binding. It need not be a
// purchasable unit in tables_, and must never enter the unit slot allocator.
std::optional<std::size_t> LiveSessionView::grow_land_transport(const units::LandLandingData& transport,
        const std::optional<std::size_t> recipe) {
    auto& population = *arrival_slots_.population;
    auto& renderer = *arrival_slots_.renderer;
    const auto& files = *arrival_slots_.filesystem;
    const auto composed = population.placed_units();
    const auto ship = composed.size();
    const PlayUploads play_uploads(&renderer, phase_ == Phase::running);
    if (recipe) {
        // Simultaneous copies share immutable model assets and players. Each
        // receives its own pose below before the frame is submitted.
        const auto copy = composed[*recipe];
        const auto result = population.append_model_proxies(renderer, *recipe, std::span(&copy, 1));
        if (result.outcome != GodotRenderer::ProxyOutcome::reserved) return {};
    } else {
        const auto object = arrival_slots_.catalog->resolve(transport.type, data::Category::game_object);
        if (!object) return {};
        const auto override_name = tag_text(object.value(), "Land_Model_Anim_Override_Name");
        const auto first = [&](const std::string_view name) {
            const auto paths = animation::model_clip_paths(transport.model, *animation::clip_type_index(name),
                [&](const std::string& path) { return static_cast<bool>(files.stat(path)); }, override_name);
            return paths.empty() ? std::string{} : paths.front();
        };
        BattleScene::PlacedUnit placed;
        placed.object_id = transport.type;
        placed.team_colour = model_colour(player_, transport.type);
        placed.launch_slot = true;
        if (transport.landing_clip_frames) placed.clip = first("LAND");
        if (transport.takeoff_clip_frames) {
            if (transport.landing_clip_frames) placed.alternate_clip = first("TAKEOFF");
            else placed.clip = first("TAKEOFF");
        }
        if (placed.clip.empty() || !population.append_live_ships(renderer, files, std::span(&placed, 1))) return {};
    }
    if (!population.live_ship_drawn(ship) || population.live_hull_entities(ship).empty() || !population.live_clip(ship))
        return {};
    return ship;
}

// The breakoff props follow the unit into its slot, including landed members.
void LiveSessionView::bind_debris(const sim::EntityId entity, const std::size_t ship) {
    if (!debris_ || !tables_ || !effects_combat() || !arrival_slots_.population || !arrival_slots_.renderer
        || !arrival_slots_.filesystem) return;
    adopt_composed_slots(arrival_slots_.population->placed_units());
    const PlayUploads play_uploads(arrival_slots_.renderer, phase_ == Phase::running);
    debris_->bind(entity, ship, *tables_, *effects_combat(), placed_ships_, *arrival_slots_.population,
                  *arrival_slots_.renderer, *arrival_slots_.filesystem, battle_frame_.reached);
}

std::optional<std::size_t> LiveSessionView::grow_launch_slot(const sim::EntityId entity,
    const tactical::TypeId type, const tactical::PlayerId owner, const std::optional<std::uint64_t> stepped) {
    // Planned launches may outgrow the warm pool. Purchase provenance remains
    // necessary for other skirmish types; a shared menu entry alone is insufficient.
    const auto* team = squadron_of(entity);
    // A carrier can select a tech-tier roster absent from the initial warm plan,
    // including after a purchase or tech change. The sim publishes launch provenance.
    const bool launch = launch_demanded(owner, type) || squadron_launched(entity)
        || (team && squadron_launched(team->container));
    // #6992: a structure a land pad completes into appears after tick zero without a planned slot. Like a launch it is
    // drawn in the frame it appears (a pad's owner is looking at it); only the load-time recipe note below stays launch-only.
    // #7251: a member of a company that lands after tick zero (a bought reinforcement) is the same: the player is looking at the
    // landing point, so its slot is composed in the frame the members appear. Start-roster members are bound at load and never
    // reach this function; the squad root of a company is a container and gets no slot.
    // LC-60: a bombing run's bombers appear the same way, in the frame the run starts.
    const bool landed_member = options_.land && (land_member_types_.contains(type) || land_bomber_types_.contains(type));
    const bool structure = options_.land && (land_structure_types_.contains(type) || landed_member);
    const bool survivor = !options_.land && survivor_demand_.contains({owner, type});
    // #9156: an entity a console spawn created (on any peer) gets a model for any owner and any type: the owner's build menu
    // and the arrival budget do not decide a debug creation. The demand is this entity's alone. #10181: during play a type
    // with no model to copy is composed over frames first (plan_console_warm), so this call is then the pump's.
    const bool debug_spawn = !options_.land && entity != 0 && console_spawned_.contains(entity);
    // MAT-23: the demo attract's marker scripts spawn their fleets. No purchase or launch plan names them, and no player
    // is waiting on the frame: they get their models when they appear.
    const bool scripted_demo = live_session::is_attract(options_);
    // A launched craft must be drawn in the frame it launches: planned launches are exempt from the per-frame
    // arrival budget (their count is bounded by the plan's simultaneous maximum; warm_launches sets how many are
    // composed at load). Only purchases and reinforcement pools wait for the budget.
    if (!arrival_slots_.population || !arrival_slots_.renderer || !arrival_slots_.filesystem || !arrival_slots_.catalog
        || (!launch && !structure && !survivor && !debug_spawn && !scripted_demo && !arrival_slots_.remaining) || arrival_slots_.failed.contains({owner, type}) || !tables_ || !start_)
        return std::nullopt;
    if (!(setup_ && setup_->campaign) && !structure && !survivor && !debug_spawn && !scripted_demo
        && !launch && (!arrival_slots_.purchases.contains({owner, type}) || !arrivals_.contains(entity))) return std::nullopt;
    const units::UnitType* named = nullptr;
    if (const auto indexed = presentation_types_.find(type); indexed != presentation_types_.end()) named = indexed->second;
    else {
        const auto found = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& row) { return battle::type_id(row.id) == type; });
        if (found != tables_->units.end()) named = &*found;
    }
    if (named == nullptr || (named->kind == units::UnitKind::squadron && !named->members.empty()))
        return std::nullopt;
    // The warm pass's own recipe reads before Begin are planned work, not fallbacks.
    if (launch && !warm_recipe_read_) note_preload_fallback(owner, named->id,
        launch_demanded(owner, type) ? "capacity_exhausted" : "unplanned_roster", launch_carrier(entity));
    if (survivor && phase_ == Phase::running) note_preload_fallback(owner, named->id, "survivor_capacity_exhausted");
    const auto growth_started = std::chrono::steady_clock::now();
    struct ReadScope final {
        std::uint64_t& total;
        std::uint64_t& frame;
        bool launch;
        std::uint64_t before{core::load_profile::asset_read_bytes};
        ~ReadScope() {
            if (!launch) return;
            const auto bytes = core::load_profile::asset_read_bytes - before;
            total += bytes;
            frame += bytes;
        }
    } reads{arrival_slots_.launch_read_bytes, arrival_slots_.frame_launch_read_bytes, launch || survivor};
    FrameTimer growth_timer(trace_frames_ ? &arrival_slots_.growth_ms : nullptr, true);
    std::optional<core::load_profile::DetailScope> slot_phase; // detail only: which part of this step the time goes to
    slot_phase.emplace(core::load_profile::Phase::slot_prologue);
    if (!launch && !structure && !survivor && !debug_spawn && !scripted_demo) --arrival_slots_.remaining; // deterministic work budget, independent of elapsed frame time
    // Before adding a hull and its death clone.
    adopt_composed_slots(arrival_slots_.population->placed_units());
    // #10181: a model of this owner and type that already stands in a slot (alive or dying; a free one was bound before
    // this call) is copied, as the hangar warm does: no file is read and nothing is composed again.
    if (!stepped && !options_.land) {
        if (const auto recipe = composed_recipe_slot(owner, named->id);
            recipe && append_recipe_copy(*arrival_slots_.population, *arrival_slots_.renderer, *recipe)) {
            core::load_profile::slot_grown(survivor ? "destruction_survivor" : launch ? "launch" : debug_spawn ? "console_spawn" : "purchase");
            ++arrival_slots_.grown;
            ++arrival_slots_.frame_grown;
            if (debug_spawn && !launch && !survivor)
                godot::UtilityFunctions::print("EAWR console spawn drawn: owner=", static_cast<std::int64_t>(owner), " type=",
                    godot::String::utf8(named->id.c_str()), " entity=", static_cast<std::int64_t>(entity), " copied=1");
            return launch_slots_.back().ship;
        }
    }
    const auto first_ship = placed_ships_.size();
    battle::StartUnit anchor;
    // The origin is only a composition anchor: appended pieces stay hidden until posed.
    anchor.state.owner = owner;
    const auto colour = std::find_if(start_->players.begin(), start_->players.end(),
        [&](const auto& row) { return row.player.player_id == owner; });
    bool proxy_owner = false;
    for (const auto& demand : arrival_slots_.plan.rows) if (demand.type == named->id
        && demand.source == battle::ArrivalSource::ability_object) { proxy_owner = true; break; }
    if (!proxy_owner) for (const auto& holder : tables_->units) {
        if ((holder.buzz_droids && holder.buzz_droids->object_type == named->id)
            || (holder.team_buzz_droids && holder.team_buzz_droids->object_type == named->id)) {
            proxy_owner = true;
            break;
        }
    }
    slot_phase.emplace(core::load_profile::Phase::slot_launch_slot);
    add_launch_slot(*arrival_slots_.filesystem, *arrival_slots_.catalog, named->id, anchor,
        colour != start_->players.end() ? colour->colour : std::optional<battle::LobbyColour>{}, 0, proxy_owner,
        source_label(survivor ? battle::ArrivalSource::destruction_survivor
            : launch ? battle::ArrivalSource::launch : battle::ArrivalSource::purchase));
    core::load_profile::slot_grown(survivor ? "destruction_survivor" : launch ? "launch" : debug_spawn ? "console_spawn" : "purchase");
    const auto slot_index = launch_slots_.size() - 1;
    slot_phase.emplace(core::load_profile::Phase::slot_death_clone);
    if (auto clone = prepare_death_clone(*arrival_slots_.filesystem, *arrival_slots_.catalog, first_ship, entity)) {
        launch_slots_[slot_index].clone = launch_clones_.size();
        launch_clones_.push_back(std::move(*clone));
    }
    slot_phase.emplace(core::load_profile::Phase::slot_ship_meta);
    const auto exists = [&](const std::string& path) { return static_cast<bool>(arrival_slots_.filesystem->stat(path)); };
    for (auto& ship : std::span(placed_ships_).subspan(first_ship)) {
        const auto* model = tables_->find(ship.object_id);
        if (!model) continue;
        const auto has = [&](const std::string_view ability) {
            return std::any_of(model->abilities.begin(), model->abilities.end(),
                [&](const auto& row) { return row.type == ability; });
        };
        // Only the living member plays move/turn/attack. A clone in the same append owns its death clip.
        ship.land_motion = landed_member && !ship.death_clone;
        if (ship.land_motion) bind_duel_clips(ship);
        mark_ability_shells(ship, model);
        if (!ship.clip.empty() || !has("SPOILER_LOCK")) continue;
        const auto object = arrival_slots_.catalog->resolve(ship.object_id, data::Category::game_object);
        if (!object) continue;
        const auto path = space_model_path(object.value());
        const auto override_name = tag_text(object.value(), "Space_Model_Anim_Override_Name");
        const auto deploy = animation::model_clip_paths(path, animation::clip_types::deploy, exists, override_name);
        const auto undeploy = animation::model_clip_paths(path, animation::clip_types::undeploy, exists, override_name);
        if (!deploy.empty() && !undeploy.empty()) { ship.clip = deploy.front(); ship.alternate_clip = undeploy.front(); }
    }
    slot_phase.emplace(core::load_profile::Phase::slot_append);
    const PlayUploads play_uploads(arrival_slots_.renderer, phase_ == Phase::running);
    if (stepped) {
        // The compose runs as steps the warm pump spreads over frames; the slot is not usable until they are done.
        if (!arrival_slots_.population->begin_live_append(*arrival_slots_.renderer, *arrival_slots_.filesystem,
                std::span(placed_ships_).subspan(first_ship), *stepped)) {
            launch_slots_[slot_index].bound = true;
            launch_slots_[slot_index].shadow_bound = true;
            arrival_slots_.failed.emplace(owner, type);
            arrival_slots_.failure = arrival_slots_.population->failure();
            if (arrival_slots_.failure.empty()) arrival_slots_.failure = "arrival type has no drawable model: " + named->id;
            note_growth_failed(named->id, entity);
            return std::nullopt;
        }
        launch_slots_[slot_index].bound = true;
        launch_slots_[slot_index].shadow_bound = true;
        return first_ship;
    }
    if (!arrival_slots_.population->append_live_ships(*arrival_slots_.renderer, *arrival_slots_.filesystem,
            std::span(placed_ships_).subspan(first_ship)) || !arrival_slots_.population->live_ship_drawn(first_ship)) {
        // An undrawable authored type is reported once; retrying it each frame would allocate forever.
        launch_slots_[slot_index].bound = true;
        launch_slots_[slot_index].shadow_bound = true;
        arrival_slots_.failed.emplace(owner, type);
        arrival_slots_.failure = arrival_slots_.population->failure();
        if (arrival_slots_.failure.empty()) arrival_slots_.failure = "arrival type has no drawable model: " + named->id;
        note_growth_failed(named->id, entity);
        return std::nullopt;
    }
    slot_phase.reset();
    ++arrival_slots_.grown;
    ++arrival_slots_.frame_grown;
    // #9156: the one trace of a console spawn getting its model (a player's run writes no report).
    if (debug_spawn && !launch && !survivor)
        godot::UtilityFunctions::print("EAWR console spawn drawn: owner=", static_cast<std::int64_t>(owner), " type=",
            godot::String::utf8(named->id.c_str()), " entity=", static_cast<std::int64_t>(entity));
    if (launch && trace_frames_) {
        // Every launch growth, not only the first of a type: planned capacity against the slots that exist and hold a
        // craft now, what the growth cost and read. Only with the trace on: this path is already a hitch.
        std::size_t planned = 0, slots = 0, alive = 0;
        for (const auto& row : arrival_slots_.plan.rows)
            if (row.source == battle::ArrivalSource::launch && row.owner == owner && row.type == named->id)
                planned += row.simultaneous_maximum;
        for (const auto& slot : launch_slots_)
            if (slot.required_station == 0 && slot.station_owner == owner
                && placed_ships_[slot.ship].object_id == named->id) {
                ++slots;
                if (slot.bound) ++alive;
            }
        const auto milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - growth_started).count();
        godot::UtilityFunctions::print(warm_recipe_read_ ? "EAWR hangar recipe read: owner=" : "EAWR hangar launch growth: owner=",
            static_cast<std::int64_t>(owner), " type=", godot::String::utf8(named->id.c_str()),
            " planned=", static_cast<std::int64_t>(planned), " slots=", static_cast<std::int64_t>(slots),
            " alive=", static_cast<std::int64_t>(alive), " carrier=", godot::String::utf8(launch_carrier(entity).c_str()),
            " ms=", milliseconds,
            " bytes=", static_cast<std::int64_t>(core::load_profile::asset_read_bytes - reads.before));
    }
    return first_ship;
}

presentation::live::SpaceConsoleBody LiveSessionView::space_console_body(const units::UnitType& type) const {
    if (!arrival_slots_.filesystem || !arrival_slots_.catalog || !tables_) return {true, true}; // not bound yet: no claim either way
    return presentation::live::space_console_body(*arrival_slots_.catalog, *tables_, type, [this](const std::string_view name) {
        return presentation::live::holds_space_model(*arrival_slots_.filesystem, name);
    });
}

const tactical::Squadron* LiveSessionView::squadron_of(const sim::EntityId craft) const noexcept {
    const auto container = squadron_of_.find(craft);
    if (container == squadron_of_.end()) return nullptr;
    const auto squadron = squadrons_.find(container->second);
    return squadron == squadrons_.end() ? nullptr : &squadron->second;
}

// ---- #5097 PR 2: warm the hangars of ships that are queued, pooled or called in --------------------------------------
namespace {
// Proxy copies one frame appends at most. A copy shares its recipe's textures and meshes (no read, no decode), so this
// bounds only the renderer calls of a frame. They stop earlier once they have taken hangar_step_budget_ms.
constexpr std::size_t hangar_copies_per_frame = 6;
// Frames a recipe commit waits for the read-ahead. A reinforcement delay is seconds (hundreds of frames); past this
// the commit goes on and the append decodes what is still missing itself (counted as `late`).
constexpr std::size_t hangar_wait_frames = 1800;
// Recipe plans a worker builds at once. The textures themselves are read one plan at a time, oldest first.
constexpr std::size_t hangar_plans_ahead = 3;
// Main-thread time the compose steps of a recipe, or the copies of one, may take in one frame (a step itself is one
// surface upload).
constexpr double hangar_step_budget_ms = 3.0;
// #10181: the same while a console spawn waits for its model: the ship is already on the field, so it takes more of
// each frame. Our own presentation choice.
constexpr double console_step_budget_ms = 8.0;
} // namespace

std::optional<std::size_t> LiveSessionView::hangar_recipe_slot(const tactical::PlayerId owner, const std::string& craft) const {
    for (std::size_t index = 0; index < launch_slots_.size(); ++index) {
        const auto& slot = launch_slots_[index];
        if (slot.required_station == 0 && slot.station_owner == owner && placed_ships_[slot.ship].object_id == craft) return index;
    }
    return std::nullopt;
}

std::optional<std::size_t> LiveSessionView::composed_recipe_slot(const tactical::PlayerId owner, const std::string& craft) const {
    for (std::size_t index = 0; index < launch_slots_.size(); ++index) {
        const auto& slot = launch_slots_[index];
        if (slot.required_station != 0 || slot.station_owner != owner || placed_ships_[slot.ship].object_id != craft
            || !arrival_slots_.population || !arrival_slots_.population->live_ship_drawn(slot.ship)) continue;
        // A slot still composing over frames has no pieces to copy yet.
        if (std::any_of(hangar_warm_jobs_.begin(), hangar_warm_jobs_.end(),
                [&](const auto& job) { return job.composing && job.slot_index == index; })) continue;
        return index;
    }
    return std::nullopt;
}

bool LiveSessionView::model_pending(const tactical::PlayerId owner, const tactical::TypeId type) const {
    for (const auto& job : hangar_warm_jobs_) {
        if (job.urgent && job.added == 0 && job.owner == owner && battle::type_id(job.craft) == type)
            return !composed_recipe_slot(owner, job.craft);
    }
    return false;
}

bool LiveSessionView::append_recipe_copy(BattleScene& population, GodotRenderer& renderer, const std::size_t recipe_index) {
    // One hull and its death clone, as the load-time warm pass makes them: the proxies share the recipe's immutable assets
    // and own their mutable state, so nothing is read or decoded here. A hull that outlives a refused clone stays hidden.
    const LaunchSlot recipe = launch_slots_[recipe_index];
    // A death clone that already played is parked; its pieces come back first, or the copy would have none.
    if (recipe.clone) population.restore_live_ship(renderer, launch_clones_[*recipe.clone].ship);
    adopt_composed_slots(population.placed_units());
    const auto first = placed_ships_.size();
    if (first >= std::numeric_limits<sim::EntityId>::max() / 4U) return false;
    auto hull = placed_ships_[recipe.ship];
    hull.live_entity = std::numeric_limits<sim::EntityId>::max() / 2U + first;
    std::optional<DeathClone> clone;
    std::optional<BattleScene::PlacedUnit> wreck;
    if (recipe.clone) {
        clone = launch_clones_[*recipe.clone];
        wreck = placed_ships_[clone->ship];
        wreck->live_entity = std::numeric_limits<sim::EntityId>::max() - hull.live_entity;
        clone->ship = first + 1;
    }
    space::reserve_geometric(placed_ships_, first + (wreck ? 2U : 1U));
    space::reserve_geometric(launch_slots_, launch_slots_.size() + 1);
    space::reserve_geometric(launch_clones_, launch_clones_.size() + (clone ? 1U : 0U));
    const auto appended = population.append_model_proxies(renderer, recipe.ship, std::span(&hull, 1));
    // The hand-out's invariant: the slot this view numbers is the slot the model went to. Any other one holds another
    // model (a projectile pool's), which the craft would be drawn with.
    if (appended.outcome != GodotRenderer::ProxyOutcome::reserved || appended.first_slot != first) return false;
    arrival_slots_.hangar_proxy_bytes += appended.bytes;
    placed_ships_.push_back(std::move(hull));
    population.rest_live_ship(renderer, first); // the source may be mid S-foil or deploy; a new unit starts at rest
    if (wreck) {
        const auto added = population.append_model_proxies(renderer, launch_clones_[*recipe.clone].ship, std::span(&*wreck, 1));
        if (added.outcome != GodotRenderer::ProxyOutcome::reserved || added.first_slot != first + 1) return false;
        arrival_slots_.hangar_proxy_bytes += added.bytes;
        placed_ships_.push_back(std::move(*wreck));
        population.rest_live_ship(renderer, first + 1);
    }
    auto slot = recipe;
    slot.ship = first;
    slot.bound = slot.shadow_bound = false;
    slot.clone.reset();
    if (clone) {
        slot.clone = launch_clones_.size();
        launch_clones_.push_back(std::move(*clone));
    }
    launch_slots_.push_back(slot);
    return true;
}

// The hangar of a type at the owner's tech: the most any authored tier up to it starts a craft with (the tier the sim
// picks when the ship launches is one of them). Mixed and repeated squadron members and nested hangars expand.
std::optional<CampaignWarmType> LiveSessionView::hangar_of(const tactical::PlayerId who, const std::string& name,
                                                          const std::uint32_t level) const {
    const auto id = battle::type_id(name);
    // A squadron or company is bought and called in as one container: open its members, whose own hangars launch.
    if (const auto named = hangar_names_.find(id); named != hangar_names_.end()
        && named->second->kind == units::UnitKind::squadron && !named->second->members.empty()) {
        RosterCraft members;
        for (const auto& member : named->second->members)
            if (member.craft != name) members.emplace_back(member.craft, 1);
        return CampaignWarmType{who, name, largest_roster_up_to(std::span(&members, 1), 0), true};
    }
    bool complete = true;
    const auto craft_of = [&](const tactical::SpawnerProfile& profile) {
        RosterCraft craft;
        for (const auto& entry : profile.entries) {
            if (entry.starting <= 0) continue;
            const auto squadron = hangar_names_.find(entry.squadron);
            if (squadron == hangar_names_.end()) { complete = false; continue; }
            const auto starting = static_cast<std::size_t>(entry.starting);
            if (squadron->second->members.empty()) craft.emplace_back(squadron->second->id, starting);
            for (const auto& member : squadron->second->members) craft.emplace_back(member.craft, starting);
        }
        return craft;
    };
    std::vector<RosterCraft> tiers;
    if (const auto found = motion()->squadrons.tech_spawners.find(id); found != motion()->squadrons.tech_spawners.end()) {
        // The last entry is the invalid tech.
        for (std::size_t tier = 0; tier + 1U < found->second.size(); ++tier) tiers.push_back(craft_of(found->second[tier]));
    } else if (const auto* profile = motion()->squadrons.find_spawner(id, who)) {
        tiers.push_back(craft_of(*profile));
    } else {
        return std::nullopt;
    }
    return CampaignWarmType{who, name, largest_roster_up_to(tiers, level), complete};
}

// What a recipe composes: the craft's hull and its death clone, as grow_launch_slot stages them.
std::vector<BattleScene::PlacedUnit> LiveSessionView::staged_recipe(const std::string& craft) const {
    std::vector<BattleScene::PlacedUnit> staged;
    BattleScene::PlacedUnit hull;
    hull.object_id = craft;
    hull.live_entity = std::numeric_limits<sim::EntityId>::max() / 4U + launch_slots_.size();
    hull.launch_slot = true;
    if (const auto* unit = tables_->find(craft)) {
        hull.construction = unit->under_construction;
        mark_ability_shells(hull, unit);
    }
    staged.push_back(hull);
    if (!arrival_slots_.catalog) return staged;
    const auto object = arrival_slots_.catalog->resolve(craft, data::Category::game_object);
    if (!object) return staged;
    std::vector<std::string> entries;
    for (const data::EffectiveValue& value : object.value().values) {
        const std::string_view name = value.value.name;
        constexpr std::string_view wanted = "Death_Clone";
        if (name.size() == wanted.size() && std::equal(name.begin(), name.end(), wanted.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            })) entries.push_back(value.value.raw_text);
    }
    if (const auto clone = animation::death_clone_type(entries)) {
        BattleScene::PlacedUnit wreck;
        wreck.object_id = *clone;
        wreck.live_entity = std::numeric_limits<sim::EntityId>::max() - hull.live_entity;
        wreck.death_clone = true;
        staged.push_back(std::move(wreck));
    }
    return staged;
}

void LiveSessionView::queue_hangar_job(const HangarWarmWant& want, const bool urgent) {
    // A craft without a drawable model never gets a slot: every plan that names it again would queue it again.
    if (arrival_slots_.failed.contains({want.owner, battle::type_id(want.craft)})) return;
    HangarWarmJob job;
    job.owner = want.owner;
    job.craft = want.craft;
    job.slots = want.slots;
    job.have = want.have;
    job.urgent = urgent;
    // The launches (and any later purchase) of the craft are planned work from here on, not a fallback.
    arrival_slots_.plan.add(want.owner, want.craft, want.slots - want.have, battle::ArrivalSource::launch, 0);
    launch_demand_valid_ = false;
    ++arrival_slots_.hangar_planned;
    if (want.have == 0) job.staged = staged_recipe(want.craft);
    if (urgent) insert_urgent_job(std::move(job));
    else hangar_warm_jobs_.push_back(std::move(job));
}

void LiveSessionView::insert_urgent_job(HangarWarmJob job) {
    // The scene reads one read-ahead at a time, the oldest ticket first, so every job that holds one stays ahead.
    auto at = hangar_warm_jobs_.begin();
    for (auto entry = hangar_warm_jobs_.begin(); entry != hangar_warm_jobs_.end(); ++entry)
        if (entry->composing || entry->ticket != 0) at = std::next(entry);
    while (at != hangar_warm_jobs_.end() && at->urgent && (at->console_entity != 0 || job.console_entity == 0)) ++at;
    hangar_warm_jobs_.insert(at, std::move(job));
}

bool LiveSessionView::hurry_hangar_job(const tactical::PlayerId owner, const std::string& craft, const sim::EntityId console_entity) {
    const auto found = std::find_if(hangar_warm_jobs_.begin(), hangar_warm_jobs_.end(), [&](const auto& job) {
        return job.owner == owner && job.craft == craft && job.have == 0 && job.added == 0;
    });
    if (found == hangar_warm_jobs_.end()) return false;
    found->urgent = true;
    if (console_entity != 0 && found->console_entity == 0) {
        found->console_entity = console_entity;
        found->asked = std::chrono::steady_clock::now();
    }
    if (!found->started) {
        HangarWarmJob job = std::move(*found);
        hangar_warm_jobs_.erase(found);
        insert_urgent_job(std::move(job));
    }
    return true;
}

// #10181: a console spawn appears with no plan behind it. When its owner has no slot of the type, the model is read on a
// worker and composed over frames like a hangar craft, ahead of the others; ship_of waits for it. The unit itself is in
// the simulation from the tick the command ran; only its drawing waits.
void LiveSessionView::plan_console_warm(const tactical::TacticalSnapshot& snapshot) {
    for (const auto& instance : snapshot.instances()) {
        if (instance.script_identity == 0 || !presentation::console::is_console_spawn_identity(instance.script_identity)
            || !console_planned_.insert(instance.entity_id).second) continue;
        console_spawned_.insert(instance.entity_id); // publish_frame_snapshot marks it only later in this frame
        const auto named = hangar_names_.find(instance.type_id);
        // A container has no model; its craft are instances of their own.
        if (named == hangar_names_.end() || (named->second->kind == units::UnitKind::squadron && !named->second->members.empty())
            || arrival_slots_.failed.contains({instance.owner, instance.type_id})) continue;
        const std::string& craft = named->second->id;
        if (hurry_hangar_job(instance.owner, craft, instance.entity_id) || hangar_recipe_slot(instance.owner, craft)) continue;
        HangarWarmJob job;
        job.owner = instance.owner;
        job.craft = craft;
        job.slots = 1;
        job.urgent = true;
        job.console_entity = instance.entity_id;
        job.asked = std::chrono::steady_clock::now();
        job.staged = staged_recipe(craft);
        insert_urgent_job(std::move(job));
    }
}

// The type, its company members, the craft its hangar launches and the wrecks all of these leave.
void LiveSessionView::want_textures(const tactical::PlayerId owner, const std::string& name, const std::uint32_t tech) {
    std::vector<std::string> names{name};
    if (const auto hangar = hangar_of(owner, name, tech)) {
        for (const auto& [craft, count] : hangar->hangar) names.push_back(craft);
    }
    if (const auto found = hangar_names_.find(battle::type_id(name)); found != hangar_names_.end()) {
        for (const auto& member : found->second->members) names.push_back(member.craft);
    }
    for (const std::string& wanted : names) {
        if (!texture_wanted_.insert(wanted).second || !arrival_slots_.catalog) continue;
        const auto object = arrival_slots_.catalog->resolve(wanted, data::Category::game_object);
        if (!object) continue;
        std::vector<std::string> entries;
        for (const data::EffectiveValue& value : object.value().values) {
            const std::string_view tag = value.value.name;
            constexpr std::string_view death = "Death_Clone";
            if (tag.size() == death.size() && std::equal(tag.begin(), tag.end(), death.begin(), [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                })) entries.push_back(value.value.raw_text);
        }
        for (auto& clone : animation::death_clone_types(entries)) texture_wanted_.insert(std::move(clone));
    }
}

void LiveSessionView::want_field_textures(const tactical::TacticalSnapshot& snapshot) {
    if (snapshot.completed_tick() == texture_field_tick_) return;
    texture_field_tick_ = snapshot.completed_tick();
    for (const auto& instance : snapshot.instances()) {
        if (!texture_field_.insert(instance.type_id).second) continue;
        if (const auto named = hangar_names_.find(instance.type_id); named != hangar_names_.end())
            want_textures(instance.owner, named->second->id, 0);
    }
}

void LiveSessionView::plan_hangar_warm_for(const units::UnitType& type, const tactical::PlayerId owner, const std::uint32_t tech) {
    const auto lookup = [this](const tactical::PlayerId who, const std::string& name, const std::uint32_t level) {
        return hangar_of(who, name, level);
    };
    std::map<std::pair<tactical::PlayerId, std::string>, std::size_t> existing;
    for (const auto& slot : launch_slots_)
        if (slot.required_station == 0) ++existing[{slot.station_owner, placed_ships_[slot.ship].object_id}];
    add_queued_slots(existing, hangar_warm_jobs_);
    auto plan = plan_hangar_warm({owner, type.id, tech}, lookup, existing);
    // The ship's own hull, when no slot of it exists (an option a tech level unlocked after the load composed them).
    const bool container = type.kind == units::UnitKind::squadron && !type.members.empty();
    if (!container && !existing.contains({owner, type.id})) plan.wants.insert(plan.wants.begin(), HangarWarmWant{owner, type.id, 1, 0});
    if (!plan.complete) note_preload_fallback(owner, type.id, "unknown_roster");
    for (const auto& want : plan.wants) queue_hangar_job(want);
}

// Carriers that stand on the field launch beside each other: ships of one type that came one by one, an upgraded station
// or a tech level that changed a roster need slots the one-ship look at the build queue did not plan.
void LiveSessionView::plan_field_hangar_warm(const tactical::TacticalSnapshot& snapshot) {
    if (snapshot.completed_tick() == hangar_field_tick_) return;
    hangar_field_tick_ = snapshot.completed_tick();
    std::map<tactical::PlayerId, std::uint32_t> tech;
    for (const auto& economy : snapshot.economy()) tech.emplace(economy.player, economy.tech_level);
    std::map<std::tuple<tactical::PlayerId, tactical::TypeId, std::uint32_t>, std::size_t> carriers;
    std::set<std::pair<tactical::PlayerId, tactical::TypeId>> spawned; // #10181: carriers a console spawn created
    for (const auto& instance : snapshot.instances()) {
        if (!motion()->squadrons.tech_spawners.contains(instance.type_id)
            && !motion()->squadrons.find_spawner(instance.type_id, instance.owner)) continue;
        if (instance.script_identity != 0 && presentation::console::is_console_spawn_identity(instance.script_identity))
            spawned.emplace(instance.owner, instance.type_id);
        const auto level = tech.find(instance.owner);
        ++carriers[{instance.owner, instance.type_id, level == tech.end() ? 0U : level->second}];
    }
    if (carriers == hangar_field_) return;
    hangar_field_ = std::move(carriers);
    std::vector<CampaignWarmType> types;
    std::vector<CampaignWarmSeed> seeds;
    std::set<std::pair<tactical::PlayerId, std::string>> urgent; // the craft a console-spawned carrier launches
    for (const auto& [key, count] : hangar_field_) {
        const auto& [owner, type, level] = key;
        const auto named = hangar_names_.find(type);
        // A container's members are alive and hold their slots already.
        if (named == hangar_names_.end()
            || (named->second->kind == units::UnitKind::squadron && !named->second->members.empty())) continue;
        auto hangar = hangar_of(owner, named->second->id, level);
        if (!hangar) continue;
        if (spawned.contains({owner, type}))
            for (const auto& [craft, starting] : hangar->hangar) urgent.emplace(owner, craft);
        seeds.push_back({owner, named->second->id, count, 0});
        types.push_back(std::move(*hangar));
    }
    std::map<std::pair<tactical::PlayerId, std::string>, std::size_t> existing;
    for (const auto& slot : launch_slots_)
        if (slot.required_station == 0) ++existing[{slot.station_owner, placed_ships_[slot.ship].object_id}];
    add_queued_slots(existing, hangar_warm_jobs_);
    for (const auto& want : plan_field_hangars(seeds, types, existing)) queue_hangar_job(want, urgent.contains({want.owner, want.craft}));
    // A job of the craft that was already waiting goes up too.
    for (const auto& [owner, craft] : urgent) static_cast<void>(hurry_hangar_job(owner, craft, 0));
}

void LiveSessionView::pump_hangar_warm(BattleScene& population, GodotRenderer& renderer,
                                       const tactical::TacticalSnapshot& snapshot) {
    arrival_slots_.hangar_frame_ms = 0.0;
    arrival_slots_.hangar_frame_slots = 0;
    if (options_.land || phase_ == Phase::loading || phase_ == Phase::ready || !motion() || !tables_ || !start_
        || !arrival_slots_.filesystem || !arrival_slots_.catalog) return;
    // 1. Look at what every owner has queued, pooled or called in; plan each (type, owner, tech) once.
    if (hangar_names_.empty()) for (const auto& type : tables_->units) hangar_names_.emplace(battle::type_id(type.id), &type);
    const auto note = [&](const tactical::PlayerId owner, const tactical::TypeId type, const std::uint32_t tech) {
        const auto* hero = economy_.hero(type);
        const auto named = hangar_names_.find(hero ? hero->deployed : type);
        if (named == hangar_names_.end() || !hangar_warm_seen_.note(owner, named->first, tech)) return;
        want_textures(owner, named->second->id, tech);
        plan_hangar_warm_for(*named->second, owner, tech);
    };
    try {
        for (const auto& economy : snapshot.economy()) {
            // Queue 0 holds the units; queue 1 the upgrades, which launch nothing.
            for (const auto& entry : economy.queues[0]) note(economy.player, entry.type, economy.tech_level);
            for (const auto type : economy.pool) note(economy.player, type, economy.tech_level);
            for (const auto& reserve : economy.reserves)
                if (!reserve.restricted) note(economy.player, reserve.type, economy.tech_level);
        }
        plan_console_warm(snapshot); // before the field hangars: the spawned hull goes ahead of its craft
        plan_field_hangar_warm(snapshot);
        want_field_textures(snapshot);
        // Placed ships composed since the last request are asked for too.
        if (const std::pair asked{texture_wanted_.size(), placed_ships_.size()}; asked != texture_asked_) {
            texture_asked_ = asked;
            population.prefetch_textures(renderer, texture_wanted_);
        }
    } catch (const std::bad_alloc&) {
        // What is dropped must give its read-ahead back, or the scene's oldest ticket never finishes (see abandon_hangar_jobs).
        abandon_hangar_jobs(hangar_warm_jobs_, [&](const std::uint64_t ticket) { population.arrival_ahead_release(ticket); });
        return;
    }
    if (hangar_warm_jobs_.empty()) return;
    FrameTimer timer(&arrival_slots_.hangar_frame_ms);
    bool console_waits = false;
    for (auto& job : hangar_warm_jobs_) {
        if (job.console_entity == 0 || job.added != 0) continue;
        ++job.age_frames;
        console_waits = true;
    }
    const auto finish = [&] {
        timer.finish();
        arrival_slots_.hangar_total_ms += arrival_slots_.hangar_frame_ms;
        arrival_slots_.hangar_worst_ms = std::max(arrival_slots_.hangar_worst_ms, arrival_slots_.hangar_frame_ms);
    };
    // 2. Workers read the models and textures of the recipes still missing, a few plans at a time.
    std::size_t running = 0;
    for (auto& job : hangar_warm_jobs_) {
        if (job.started && job.ticket != 0) ++running;
    }
    for (auto& job : hangar_warm_jobs_) {
        if (job.started || running >= hangar_plans_ahead) continue;
        job.started = true;
        if (job.have == 0 && !hangar_recipe_slot(job.owner, job.craft)) {
            job.ticket = population.arrival_ahead_begin(*arrival_slots_.filesystem, job.staged);
            if (job.ticket != 0) ++running;
        }
    }
    // 3. The oldest job takes one step on this thread: its recipe (a few compose steps a frame), or a few proxy copies.
    HangarWarmJob& job = hangar_warm_jobs_.front();
    if (!job.started) { finish(); return; }
    // A ticket is the scene's oldest read-ahead until released: every way out of a job spends it.
    const auto spend = [&] {
        if (job.ticket != 0) population.arrival_ahead_release(job.ticket);
        job.ticket = 0;
    };
    const auto drop = [&] {
        spend();
        hangar_warm_jobs_.pop_front();
    };
    // No recipe came of the job: its read-ahead failed or its slot was refused. Later jobs of the craft start over.
    const auto skip = [&] {
        ++arrival_slots_.hangar_skipped;
        spend();
        const HangarWarmJob dropped = std::move(job);
        hangar_warm_jobs_.pop_front();
        if (arrival_slots_.failed.contains({dropped.owner, battle::type_id(dropped.craft)})) return;
        auto next = restart_after_dropped(hangar_warm_jobs_, dropped);
        if (!next) return;
        if (next->have == 0) next->staged = staged_recipe(next->craft);
        if (next->urgent) insert_urgent_job(std::move(*next));
        else hangar_warm_jobs_.push_back(std::move(*next));
    };
    // Trace only: which phases the compose steps spend their time in (the detailed load profile, on this thread).
    struct PhaseRecording final {
        core::load_profile::Recording* outer{core::load_profile::active};
        explicit PhaseRecording(core::load_profile::Recording* now) { if (now) core::load_profile::active = now; }
        PhaseRecording(const PhaseRecording&) = delete;
        PhaseRecording& operator=(const PhaseRecording&) = delete;
        ~PhaseRecording() { core::load_profile::active = outer; }
    };
    if (job.composing) {
        const PlayUploads play_uploads(&renderer, true);
        const auto reads_before = core::load_profile::asset_read_bytes;
        const auto started = std::chrono::steady_clock::now();
        BattleScene::AppendState state;
        {
            const PhaseRecording recording(job.phases.get());
            state = population.step_live_append(console_waits ? console_step_budget_ms : hangar_step_budget_ms);
        }
        const double step_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        job.compose_ms += step_ms;
        job.compose_worst_ms = std::max(job.compose_worst_ms, step_ms);
        ++job.compose_steps_frames;
        job.compose_read_bytes += core::load_profile::asset_read_bytes - reads_before;
        if (state == BattleScene::AppendState::pending) { finish(); return; }
        const bool drawn = state == BattleScene::AppendState::done && population.live_ship_drawn(job.first_ship);
        if (!drawn) {
            // An undrawable authored type is reported once; the slot stays reserved so nothing binds to it.
            arrival_slots_.failed.emplace(job.owner, battle::type_id(job.craft));
            arrival_slots_.failure = population.failure();
            if (arrival_slots_.failure.empty()) arrival_slots_.failure = "arrival type has no drawable model: " + job.craft;
            ++arrival_slots_.hangar_skipped;
            drop();
            finish();
            return;
        }
        launch_slots_[job.slot_index].bound = false;
        launch_slots_[job.slot_index].shadow_bound = false;
        job.composing = false;
        arrival_slots_.hangar_recipe_bytes += job.compose_read_bytes;
        arrival_slots_.hangar_ahead = population.arrival_ahead_stats();
        ++arrival_slots_.hangar_recipes;
        ++job.added;
        ++arrival_slots_.hangar_frame_slots;
        spend();
        if (job.console_entity != 0) {
            // The one trace of a console spawn getting its model, and how long it was on the field without it.
            godot::UtilityFunctions::print("EAWR console spawn drawn: owner=", static_cast<std::int64_t>(job.owner), " type=",
                godot::String::utf8(job.craft.c_str()), " entity=", static_cast<std::int64_t>(job.console_entity),
                " frames=", static_cast<std::int64_t>(job.age_frames), " ms=",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - job.asked).count());
        } else if (job.urgent) {
            // #10266: the craft of a console-spawned carrier (an urgent job with no entity of its own) get the same trace.
            godot::UtilityFunctions::print("EAWR console spawn drawn: owner=", static_cast<std::int64_t>(job.owner), " type=",
                godot::String::utf8(job.craft.c_str()), " entity=0 carrier_craft=1");
        }
        if (trace_frames_) {
            godot::UtilityFunctions::print("EAWR hangar recipe read: owner=", static_cast<std::int64_t>(job.owner),
                " type=", godot::String::utf8(job.craft.c_str()), " ms=", job.compose_ms,
                " frames=", static_cast<std::int64_t>(job.compose_steps_frames), " worst_frame_ms=", job.compose_worst_ms,
                " bytes=", static_cast<std::int64_t>(job.compose_read_bytes));
            if (job.phases) {
                std::vector<std::pair<double, std::size_t>> top;
                for (std::size_t phase = 0; phase < job.phases->costs.size(); ++phase)
                    if (job.phases->costs[phase].exclusive_ms >= 5.0) top.emplace_back(job.phases->costs[phase].exclusive_ms, phase);
                std::sort(top.begin(), top.end(), std::greater<>());
                std::string line;
                for (std::size_t i = 0; i < top.size() && i < 8; ++i) {
                    const auto& cost = job.phases->costs[top[i].second];
                    line += std::string(core::load_profile::names[top[i].second]) + "=" + std::to_string(static_cast<long>(cost.exclusive_ms))
                        + "ms/" + std::to_string(cost.calls) + " ";
                }
                godot::UtilityFunctions::print("EAWR hangar recipe phases: type=", godot::String::utf8(job.craft.c_str()), " ", godot::String::utf8(line.c_str()));
            }
        }
        if (job.urgent && job.have + job.added >= job.slots) drop(); // nothing to copy: the next job starts sooner
        finish();
        return; // the copies follow in later frames
    }
    auto recipe = hangar_recipe_slot(job.owner, job.craft);
    if (recipe) spend(); // another path made the recipe meanwhile: its read-ahead is not needed
    if (!recipe) {
        if (job.ticket == 0) { skip(); finish(); return; }
        const auto state = population.arrival_ahead_poll(job.ticket);
        if (state == BattleScene::AheadState::failed) {
            skip();
            finish();
            return;
        }
        if (state == BattleScene::AheadState::pending) {
            if (++job.waited < hangar_wait_frames) { finish(); return; }
            ++arrival_slots_.hangar_late;
        }
        // The slot growth below is planned work: keep it out of the unplanned-growth counters the launch gate reads.
        const auto grown = arrival_slots_.grown, frame_grown = arrival_slots_.frame_grown;
        const auto growth_ms = arrival_slots_.growth_ms;
        const auto read_total = arrival_slots_.launch_read_bytes, read_frame = arrival_slots_.frame_launch_read_bytes;
        population.arrival_ahead_use(job.ticket, true);
        std::optional<std::size_t> made;
        if (trace_frames_) {
            job.phases = std::make_shared<core::load_profile::Recording>();
            job.phases->detailed = true;
        }
        const auto started = std::chrono::steady_clock::now();
        try {
            struct RecipeRead final {
                bool& flag;
                explicit RecipeRead(bool& value) : flag(value) { flag = true; }
                ~RecipeRead() { flag = false; }
            } reading{warm_recipe_read_};
            const PhaseRecording recording(job.phases.get());
            made = grow_launch_slot(job.console_entity, battle::type_id(job.craft), job.owner, job.ticket);
        } catch (const std::bad_alloc&) {
            made.reset();
        }
        population.arrival_ahead_use(job.ticket, false);
        arrival_slots_.grown = grown;
        arrival_slots_.frame_grown = frame_grown;
        arrival_slots_.growth_ms = growth_ms;
        arrival_slots_.launch_read_bytes = read_total;
        arrival_slots_.frame_launch_read_bytes = read_frame;
        if (!made) { skip(); finish(); return; }
        // The ticket stays until the steps are done: they take their textures from its read-ahead.
        job.composing = true;
        job.first_ship = *made;
        job.slot_index = launch_slots_.size() - 1;
        job.compose_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        job.compose_worst_ms = job.compose_ms;
        finish();
        return; // the compose steps follow in later frames
    }
    std::size_t copies = 0;
    const auto copies_started = std::chrono::steady_clock::now();
    while (job.have + job.added < job.slots && copies < hangar_copies_per_frame) {
        // At least one a frame, so the job always ends.
        if (copies != 0 && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copies_started).count()
                >= hangar_step_budget_ms) break;
        bool appended = false;
        try {
            appended = append_recipe_copy(population, renderer, *recipe);
        } catch (const std::bad_alloc&) {
            appended = false;
        }
        if (!appended) { job.slots = job.have + job.added; break; } // refused or out of memory: what exists stands
        ++job.added;
        ++copies;
        ++arrival_slots_.hangar_copies;
        ++arrival_slots_.hangar_frame_slots;
    }
    if (job.have + job.added >= job.slots) drop();
    finish();
}

} // namespace eawr::presentation::godot_backend
