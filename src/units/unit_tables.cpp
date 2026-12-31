#include "unit_tables_decode.hpp"
#include "eawr/units/placement_index.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <cassert>

namespace eawr::units::unit_tables_detail {

void Loader::run(const std::vector<std::string>& types, const std::vector<std::string>& obstacles) {
        obstacle_ids_ = obstacles;
        load_enums(*input_.filesystem, tables_, report_);
        if (input_.domain == sim::tactical::BattleDomain::land) {
            load_land_movement_classes();
            load_land_surfaces(*input_.filesystem, tables_, report_);
        }
        for (const auto& id : types) enqueue(id, UnitKind::ship);
        core::load_profile::count(core::load_profile::Counter::queue_initial, queue_.size());
        std::size_t loaded = 0;
        if (!decode_queue(loaded)) return;
        // WSW-01/02: expand active faction mappings after the pinned fleet; do not
        // guess source names from purchase menus or instantiate a ground model.
        core::load_profile::count(core::load_profile::Counter::definition_scan_steps, input_.catalog->definitions().size());
        for (const auto& definition : input_.catalog->definitions()) {
            if (!definition.namespace_winner || definition.category != data::Category::faction) continue;
            auto faction = resolve(*input_.catalog, definition.id, data::Category::faction,
                definition.id, "faction", report_);
            if (!faction || !flag(*faction, "Is_Playable", false).value_or(false)) continue;
            record_layers(*faction);
            for (const auto tag : {"Standalone_Space_Maps_Special_Weapon_A", "Standalone_Space_Maps_Special_Weapon_B"}) {
                const auto name = trim(faction->text(tag));
                if (!name.empty()) enqueue(name, UnitKind::ship);
            }
        }
        // WBP-01, WHZ-50/51: capture points and damageable map objects need their authored
        // combat and durability profiles as well as their existing map footprints.
        for (const auto& id : obstacles) {
            auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "map object", report_);
            if (!object) continue;
            const auto hull = object->fixed("Tactical_Health", report_, false);
            const bool damageable = hull && hull->raw() > 0
                && flag(*object, "Collidable_By_Projectile_Living", false).value_or(false);
            // BHR-10: a placed marker that authors an automatic ability is a live map object serving it.
            const bool ability_source = input_.domain == sim::tactical::BattleDomain::space
                && authors_automatic_ability(*object->effective, input_.domain);
            // WHZ-01a: so is an object whose hardpoints carry a weapon, whether or not anything can damage it.
            const bool armed = input_.domain == sim::tactical::BattleDomain::space && authors_weapon_hardpoint(*object);
            // WBP-01: a placed build pad is live whether or not it is a capture point too.
            const bool pad = input_.domain == sim::tactical::BattleDomain::space && has_behavior(*object, "TACTICAL_BUILD_OBJECTS");
            if (has_behavior(*object, "CAPTURE_POINT") || pad || damageable || ability_source || armed) enqueue(id, UnitKind::ship);
        }
        // Preserve the pinned fleet/craft and capture-point order before expanding production.
        const auto drain = [&] {
            while (loaded < queue_.size() || !production_ids_.empty()) {
                if (loaded == queue_.size()) {
                    const auto pending = std::move(production_ids_);
                    production_ids_.clear();
                    for (const auto& name : pending) enqueue(name, UnitKind::ship);
                    if (loaded == queue_.size()) break;
                }
                if (!decode_queue(loaded)) return false;
            }
            return true;
        };
        if (!drain()) return;
        if (!land_release_roots_.empty()) name_land_release_roots();
        // SSU-09: the projectiles the ordinary closure reaches (what the lookup-only types add comes after them).
        const auto ordinary_projectile_count = projectile_ids_.size();
        // SSU-09: a type the mounted scripts name to Find_Object_Type is found even when nothing else reaches it. Load
        // those after the ordinary closure (which keeps its order and bytes) and mark what only they brought in.
        // Space battles only: the land loads (pads, land starts) keep their closure.
        if (input_.script_named_types && input_.domain == sim::tactical::BattleDomain::space) {
            const auto mark = queue_.size();
            ScriptTypeNames scanned;
            const auto* names = input_.scanned_script_names;
            if (names == nullptr) {
                auto scan = [&] {
                    core::load_profile::Scope scan_scope(core::load_profile::Phase::script_type_scan);
                    return script_type_names(*input_.filesystem, false, input_.campaign_scene ? input_.catalog : nullptr);
                }();
                if (!scan) report_.missing("Data/Scripts", "Find_Object_Type", "", scan.error().message);
                else scanned = std::move(scan.value());
                names = &scanned;
            }
            for (const auto& name : names->names) {
                const auto* definition = input_.catalog->find(name, data::Category::game_object);
                if (definition != nullptr) enqueue(definition->id, UnitKind::ship);
            }
            if (!drain()) return;
            // #9138: dynamic lookup candidates, including a campaign's cross-module loadout entries and squadron names,
            // when the catalog declares them as game object types; the note counts what only they brought in.
            const auto candidate_mark = queue_.size();
            std::uint64_t declared_candidates = 0;
            for (const auto& name : names->candidates) {
                const auto* definition = input_.catalog->find(name, data::Category::game_object);
                if (definition == nullptr) continue;
                ++declared_candidates;
                enqueue(definition->id, UnitKind::ship);
            }
            if (!drain()) return;
            if (declared_candidates != 0 && input_.campaign_scene)
                report_.note("Data/Scripts", "Find_Object_Type", std::to_string(queue_.size() - candidate_mark),
                    "SSU-09: " + std::to_string(declared_candidates)
                    + " declared candidates from dynamic lookups, spawns and campaign loadouts");
            else if (declared_candidates != 0)
                report_.note("Data/Scripts", "Find_Object_Type", std::to_string(queue_.size() - candidate_mark),
                    "SSU-09 (#9138): types loaded only because a script that looks a type up by a run-time name (or spawns one) "
                    "holds their name as a string; " + std::to_string(declared_candidates) + " declared names from "
                    + std::to_string(names->candidate_chunks) + " script chunks");
            // WST-45: a solo campaign's story lookups come last, so everything before them keeps its order.
            if (input_.story_lookup_names != nullptr) {
                for (const auto& name : *input_.story_lookup_names) {
                    const auto* definition = input_.catalog->find(name, data::Category::game_object);
                    if (definition != nullptr) enqueue(definition->id, UnitKind::ship);
                }
                if (!drain()) return;
            }
            std::set<std::string> added;
            for (std::size_t index = mark; index < queue_.size(); ++index) added.insert(lower(queue_[index].first));
            for (const auto& unit : tables_.units)
                if (added.contains(lower(unit.id))) tables_.script_named.push_back(unit.id);
            std::sort(tables_.script_named.begin(), tables_.script_named.end());
            tables_.script_named.erase(std::unique(tables_.script_named.begin(), tables_.script_named.end()),
                tables_.script_named.end());
        }
        core::load_profile::count(core::load_profile::Counter::queue_final, queue_.size());
        if (placement_index_) {
            // The first table's membership is now final, including invalid squadron omissions and
            // script lookups. Preserve its obstacle winners before any new placed types are admitted.
            for (const auto& id : obstacle_ids_) load_obstacle(id);
            return;
        }
        {
            core::load_profile::Scope projectile_scope(core::load_profile::Phase::unit_projectile_load);
            for (const auto& id : projectile_ids_) load_projectile(id);
            for (const auto& id : obstacle_ids_) load_obstacle(id);
            load_priority_sets(*input_.filesystem, priority_ids_, tables_, report_);
        }
        link();
        if (!input_.keep_unmatched_switches) {
            // WRB-05: an Enable_Ability matters only for a nested handler some loaded unit authors; the rest
            // (ground abilities, kinds the sim does not model) stay out of the content, and so out of its identity.
            std::set<std::string> handlers;
            for (const auto& unit : tables_.units) {
                if (tables_.is_script_named(unit.id)) continue; // SSU-09: a lookup-only type shapes no rule for the ordinary types
                for (const auto& special : unit.special_abilities) {
                    if (sim::tactical::takes_blaster_damage(special.kind)) handlers.insert(lower(special.name));
                }
            }
            for (auto& unit : tables_.units) {
                std::erase_if(unit.production.ability_enables,
                    [&](const AbilityEnable& enable) { return !handlers.contains(lower(enable.ability_name)); });
            }
        }
        std::set<std::string> damage;
        std::set<std::string> armor;
        const auto add = [](std::set<std::string>& set, const std::string_view value) {
            if (!value.empty()) set.insert(lower(value));
        };
        // AB-73, WLAB-82: an armor type only an ability authors keeps its Damage_To_Armor_Mod rows.
        const auto add_abilities = [&](std::set<std::string>& set, const auto& owner) {
            for (const auto* rows : {&owner.abilities, &owner.team_abilities})
                for (const auto& ability : *rows) add(set, ability_armor_name(ability));
        };
        for (const auto& company : tables_.land_companies) add_abilities(armor, company);
        for (const auto& unit : tables_.units) {
            add(armor, unit.armor_type);
            add(armor, unit.shield_armor_type);
            add_abilities(armor, unit);
            add(damage, unit.damage_type);
            if (unit.weapon) add(damage, unit.weapon->damage_type);
            for (const auto& hardpoint : unit.hardpoints) {
                if (hardpoint.weapon) add(damage, hardpoint.weapon->damage_type);
            }
        }
        for (const auto& projectile : tables_.projectiles) add(damage, projectile.damage_type);
        if (!tables_.script_named.empty()) {
            // SSU-09: which of these names only the lookup-only units (and the projectiles only they reach) use. They are
            // indexed after the others (damage_type_index), so the ordinary content keeps its indices.
            std::set<std::string> ordinary_projectiles;
            for (std::size_t index = 0; index < ordinary_projectile_count && index < projectile_ids_.size(); ++index)
                ordinary_projectiles.insert(lower(projectile_ids_[index]));
            std::set<std::string> ordinary_damage;
            std::set<std::string> ordinary_armor;
            for (const auto& company : tables_.land_companies)
                if (!tables_.is_script_named(company.id)) add_abilities(ordinary_armor, company);
            for (const auto& unit : tables_.units) {
                if (tables_.is_script_named(unit.id)) continue;
                add(ordinary_armor, unit.armor_type);
                add(ordinary_armor, unit.shield_armor_type);
                add_abilities(ordinary_armor, unit);
                add(ordinary_damage, unit.damage_type);
                if (unit.weapon) add(ordinary_damage, unit.weapon->damage_type);
                for (const auto& hardpoint : unit.hardpoints) {
                    if (hardpoint.weapon) add(ordinary_damage, hardpoint.weapon->damage_type);
                }
            }
            for (const auto& projectile : tables_.projectiles)
                if (ordinary_projectiles.contains(lower(projectile.id))) add(ordinary_damage, projectile.damage_type);
            for (const auto& name : damage) if (!ordinary_damage.contains(name)) tables_.lookup_only_damage_types.push_back(name);
            for (const auto& name : armor) if (!ordinary_armor.contains(name)) tables_.lookup_only_armor_types.push_back(name);
        }
        if (std::any_of(tables_.units.begin(), tables_.units.end(), [](const UnitType& unit) {
                return unit.footprint.hazard.asteroid_damage;
            })) damage.insert("damage_default");
        if (input_.domain == sim::tactical::BattleDomain::land) {
            load_land_duels();
            load_lightning_bodies();
        }
        load_constants(*input_.filesystem, damage, armor, tables_, report_);
        {
            // WHZ-51: every combat session needs the authored neutral relationship, including props.
            core::load_profile::count(core::load_profile::Counter::definition_scan_steps, input_.catalog->definitions().size());
            for (const auto& definition : input_.catalog->definitions()) {
                if (!definition.namespace_winner || !iequals(definition.type_name, "Faction")) continue;
                auto faction = resolve(*input_.catalog, definition.id, data::Category::faction, definition.id, "faction", report_);
                if (faction) record_layers(*faction);
                if (faction && flag(*faction, "Is_Neutral", false).value_or(false)) {
                    tables_.pad_neutral_factions.push_back(assets::object_type_crc(faction->effective->object_id));
                }
                // LC-110: whose infantry runs from crushers.
                if (faction && input_.domain == sim::tactical::BattleDomain::land
                    && flag(*faction, "Scatters_From_Crushers", false).value_or(false))
                    tables_.land_scattering_factions.push_back(assets::object_type_crc(faction->effective->object_id));
            }
            for (auto* factions : {&tables_.pad_neutral_factions, &tables_.land_scattering_factions}) {
                std::sort(factions->begin(), factions->end());
                factions->erase(std::unique(factions->begin(), factions->end()), factions->end());
            }
        }
        {
            // WPR-12/WBP-15: read the selected difficulty once for credits and pad construction.
            const bool needs_build_pads = input_.campaign_scene || input_.domain == sim::tactical::BattleDomain::space;
            const bool needs_pad = std::any_of(tables_.units.begin(), tables_.units.end(),
                [needs_build_pads](const UnitType& unit) { return unit.capture_point || (needs_build_pads && unit.build_pad); });
            const auto document = data::load_document(*input_.filesystem, "data/xml/difficultyadjustments.xml");
            bool credits_found = false;
            if (document) {
                for (const auto& adjustment : document.value().root.children) {
                    const auto name = std::find_if(adjustment.attributes.begin(), adjustment.attributes.end(),
                        [](const data::XmlAttribute& attribute) { return iequals(attribute.name, "Name"); });
                    if (name == adjustment.attributes.end() || !iequals(name->value, input_.difficulty)) continue;
                    for (const auto& node : adjustment.children) {
                        if (iequals(node.name, "Credit_Multiplier")) {
                            data::tag_trace::used(&node);
                            // LSL-P1; an empty or TBD value leaves the earlier one (AU-80).
                            const auto value = real(input_.difficulty, node.name, node.raw_text);
                            if (value && value->raw() >= 0) {
                                tables_.ai_credit_multiplier = *value;
                                credits_found = true;
                            }
                        } else if (needs_pad && iequals(node.name, "Space_Build_Time_Multiplier")) {
                            data::tag_trace::used(&node);
                            if (const auto value = real(input_.difficulty, node.name, node.raw_text))
                                tables_.pad_ai_build_multiplier = *value;
                        }
                    }
                }
            }
            if ((document || !iequals(input_.difficulty, "Normal_Default")) && !credits_found) {
                tables_.ai_credit_multiplier.reset();
                report_.missing(input_.difficulty, "Credit_Multiplier", {}, "requires nonnegative difficulty credit data");
            }
            if (needs_pad && (!tables_.pad_ai_build_multiplier || tables_.pad_ai_build_multiplier->raw() <= 0)) {
                report_.missing(input_.difficulty, "Space_Build_Time_Multiplier", {}, "pad construction requires positive difficulty data");
            }
        }
    }

    // Resolve cross-table references to indices once every table is loaded.
void Loader::link() {
        namespace profile = core::load_profile;
        profile::Scope link_scope(profile::Phase::unit_link);
        // One pass per table builds the case-folded name index; every link below is a hash probe that returns the
        // same row the old linear scan did: the first unit with a loaded type (xml_type) of that name, the first
        // projectile of that name, and (as before, with no early exit) the LAST priority set of that name.
        NameIndexMap unit_names;
        unit_names.reserve(tables_.units.size());
        for (std::size_t index = 0; index < tables_.units.size(); ++index) {
            if (!tables_.units[index].xml_type.empty()) unit_names.try_emplace(tables_.units[index].id, static_cast<std::uint32_t>(index));
        }
        NameIndexMap projectile_names;
        projectile_names.reserve(tables_.projectiles.size());
        for (std::size_t index = 0; index < tables_.projectiles.size(); ++index)
            projectile_names.try_emplace(tables_.projectiles[index].id, static_cast<std::uint32_t>(index));
        NameIndexMap priority_names;
        priority_names.reserve(tables_.priority_sets.size());
        for (std::size_t index = 0; index < tables_.priority_sets.size(); ++index)
            priority_names.insert_or_assign(tables_.priority_sets[index].id, static_cast<std::uint32_t>(index));
        const auto lookup = [&](const NameIndexMap& names, const std::string& id, const profile::Counter scans,
                                const profile::Counter steps) {
            profile::count(scans);
            profile::count(steps); // one probe
            const auto found = names.find(std::string_view(id));
            return found == names.end() ? no_index : found->second;
        };
        const auto unit_index = [&](const std::string& id) {
            return lookup(unit_names, id, profile::Counter::unit_index_scans, profile::Counter::unit_index_steps);
        };
        const auto projectile_index = [&](const std::string& id) {
            return lookup(projectile_names, id, profile::Counter::projectile_index_scans,
                profile::Counter::projectile_index_steps);
        };
        for (auto& unit : tables_.units) {
            for (auto& survivor : unit.destruction_survivors) survivor.type_index = unit_index(survivor.type);
            if (unit.cluster_bomb) unit.cluster_bomb->projectile_index = projectile_index(unit.cluster_bomb->bomb_type);
            for (const auto& projectile : unit.death_projectiles)
                unit.death_projectile_indices.push_back(projectile_index(projectile));
            if (!unit.retreat_self_destruct.empty()) unit.retreat_self_destruct_index = projectile_index(unit.retreat_self_destruct);
            for (auto& member : unit.members) member.craft_index = unit_index(member.craft);
            if (unit.spawner) {
                for (auto& entry : unit.spawner->starting) entry.squadron_index = unit_index(entry.squadron);
                for (auto& entry : unit.spawner->reserves) entry.squadron_index = unit_index(entry.squadron);
                for (auto* tiers : {&unit.spawner->campaign_starting, &unit.spawner->campaign_reserves})
                    for (auto& tier : *tiers)
                        for (auto& entry : tier) entry.squadron_index = unit_index(entry.squadron);
            }
            if (unit.weapon) unit.weapon->projectile_index = projectile_index(unit.weapon->projectile);
            if (!unit.alternate_projectile.empty()) unit.alternate_projectile_index = projectile_index(unit.alternate_projectile);
            for (auto* list : {&unit.abilities, &unit.team_abilities}) {
                for (auto& ability : *list) {
                    ability.projectile_index = projectile_index(ability.projectile_override);
                    ability.spawned_projectile_index = projectile_index(ability.spawned_object);
                }
            }
            for (auto& hardpoint : unit.hardpoints) {
                if (hardpoint.weapon) {
                    hardpoint.weapon->projectile_index = projectile_index(hardpoint.weapon->projectile);
                    hardpoint.weapon->charged_projectile_index = projectile_index(hardpoint.weapon->charged_projectile);
                    // A missing shot can still emit weapon_fired. Leave this slot inert without renumbering its peers.
                    if (input_.domain == sim::tactical::BattleDomain::land) {
                        const auto index = hardpoint.weapon->projectile_index;
                        const auto* shot = index == no_index ? nullptr : &tables_.projectiles[index];
                        if (!shot || !shot->max_speed || *shot->max_speed <= Fixed{}
                            || !shot->damage || !shot->max_flight_distance || shot->category.empty()) {
                            report_.missing(hardpoint.id, "Fire_Projectile_Type", hardpoint.weapon->projectile,
                                "missing or incomplete land mount projectile");
                            hardpoint.weapon.reset();
                        }
                    }
                }
            }
            if (!unit.targeting_priority_set.empty()) {
                profile::count(profile::Counter::priority_set_steps);
                const auto found = priority_names.find(std::string_view(unit.targeting_priority_set));
                if (found != priority_names.end()) unit.targeting_priority_set_index = found->second;
            }
        }
    }

} // namespace eawr::units::unit_tables_detail

namespace eawr::units {
using namespace detail;
using namespace unit_tables_detail;
namespace {

constexpr std::string_view pinned[] = {
    "Skirmish_Rebel_Star_Base_1",
    "Skirmish_Empire_Star_Base_1",
    "Corellian_Corvette",
    "Nebulon_B_Frigate",
    "Tartan_Patrol_Cruiser",
    "Acclamator_Assault_Ship",
    "Calamari_Cruiser",
    "Rebel_X-Wing_Squadron",
    "Y-Wing_Squadron",
    "TIE_Interceptor_Squadron",
    "TIE_Fighter_Squadron",
    "TIE_Bomber_Squadron",
};

// The M2 map's other object types (#71): only their footprints load.
constexpr std::string_view pinned_obstacles[] = {
    "Skirmish_Merchant_Dock",
    "N_Gravity_Well_Station",
    "Defense_Satellite_Laser_Pad",
    "Mineral_Extractor_Pad",
    "Orbital_Resource_Container",
};


} // namespace

std::optional<Fixed> sensor_range(const UnitType& type) noexcept {
    if (type.kind == UnitKind::squadron) return type.team_reveal_range;
    return type.reveal ? type.fow_reveal_range : std::nullopt;
}

std::span<const std::string_view> pinned_m2_types() noexcept {
    return pinned;
}

std::span<const std::string_view> pinned_m2_obstacles() noexcept {
    return pinned_obstacles;
}

namespace {
// The rule find() has always had: the first unit in table order whose id matches case-insensitively.
const UnitType* first_unit_scan(const std::vector<UnitType>& units, const std::string_view id) noexcept {
    for (const auto& unit : units) {
        if (iequals(unit.id, id)) return &unit;
    }
    return nullptr;
}
} // namespace

bool UnitTables::is_script_named(const std::string_view id) const noexcept {
    return std::binary_search(script_named.begin(), script_named.end(), id,
        [](const auto& a, const auto& b) { return std::string_view(a) < std::string_view(b); });
}

const UnitType* UnitTables::find(const std::string_view id) const noexcept {
    if (unit_names.built_for == units.size() && !units.empty()) {
        // A table edited in place after the load can leave a stale row: trust a hit only while it still agrees, and
        // let a miss take the scan (a miss is the rare case and costs exactly what it always did). A rename, swap or
        // reorder that keeps the unit count and gives an EARLIER row this name cannot be seen from the hit alone; such
        // an edit calls rebuild_unit_name_index(), and debug builds check every hit against the scan.
        const auto found = unit_names.first ? unit_names.first->find(id) : NameIndexMap::const_iterator{};
        if (unit_names.first && found != unit_names.first->end() && found->second < units.size()
            && iequals(units[found->second].id, id)) {
            assert(&units[found->second] == first_unit_scan(units, id)
                && "unit table edited in place after the load: call rebuild_unit_name_index()");
            return &units[found->second];
        }
    }
    return first_unit_scan(units, id);
}

void UnitTables::rebuild_unit_name_index() {
    auto names = std::make_shared<NameIndexMap>();
    names->reserve(units.size());
    for (std::size_t index = 0; index < units.size(); ++index)
        names->try_emplace(units[index].id, static_cast<std::uint32_t>(index)); // first of a name wins
    unit_names.first = std::move(names);
    unit_names.built_for = units.size();
}

static core::Result<UnitTables> load_tables(const LoadInput& input, const bool placement_index) {
    if (input.catalog == nullptr || input.filesystem == nullptr) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::missing_input);
        diagnostic.message = "load_unit_tables needs a catalog and a filesystem";
        return core::Result<UnitTables>::failure(std::move(diagnostic));
    }
    std::vector<std::string> types = input.types;
    std::vector<std::string> obstacles = input.obstacles;
    if (types.empty() && !input.types_may_be_empty) {
        for (const auto id : pinned) types.emplace_back(id);
        if (obstacles.empty()) {
            for (const auto id : pinned_obstacles) obstacles.emplace_back(id);
        }
    }
    UnitTables tables;
    tables.domain = input.domain;
    tables.campaign_scene = input.campaign_scene;
    if (input.campaign_scene) tables.campaign_ability_locks = input.campaign_ability_locks;
    Report report;
    if (!input.space_map.empty()) {
        auto source = input.filesystem->stat(input.space_map);
        if (!source) return core::Result<UnitTables>::failure(source.error());
        auto bytes = input.filesystem->open(input.space_map);
        if (!bytes) return core::Result<UnitTables>::failure(bytes.error());
        auto map = assets::load_map(bytes.value(), assets::source_from(source.value()),
                                   assets::object_type_catalog(*input.catalog));
        if (!map) return core::Result<UnitTables>::failure(map.error());
        if (map.value().kind != assets::MapKind::space) {
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(diagnostic_codes::missing_input);
            diagnostic.message = "unit hazard profiles require a space map";
            return core::Result<UnitTables>::failure(std::move(diagnostic));
        }
        // WHZ-01: selected-map records, never name-based hazard recognition.
        obstacles.clear();
        std::set<std::string> seen;
        for (const auto& placement : map.value().placements) {
            if (placement.type_candidates.empty()) {
                report.missing(input.space_map, "placed type", std::to_string(placement.key.record_ordinal),
                               "object checksum does not resolve uniquely");
                continue;
            }
            const auto& name = placement.type_candidates.front().logical_name;
            auto object = resolve(*input.catalog, name, data::Category::game_object, name, "placed type", report);
            if (!object) continue;
            if ((iequals(object->effective->type_name, "Marker") || has_behavior(*object, "MARKER")
                || boolean(object->text("Is_Marker")).value_or(false))
                && !authors_automatic_ability(*object->effective, sim::tactical::BattleDomain::space)) continue;
            if (seen.insert(lower(name)).second) obstacles.push_back(name);
        }
    }
    Loader(input, tables, report, placement_index).run(types, obstacles);
    if (input.cancel != nullptr && input.cancel->load(std::memory_order_acquire)) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::missing_input);
        diagnostic.message = "unit tables load cancelled";
        return core::Result<UnitTables>::failure(std::move(diagnostic));
    }
    if (placement_index) {
        tables.rebuild_unit_name_index();
        return core::Result<UnitTables>::success(std::move(tables));
    }
    for (auto& unit : tables.units) {
        // WAB-36: a named target handler is resolved when activated; an unresolved row
        // must not reject its whole unit. Keep every independently valid handler/profile.
        std::erase_if(unit.abilities, [&](const auto& ability) {
            using Kind = sim::tactical::AbilityKind;
            using Special = sim::tactical::SpecialAbilityKind;
            std::optional<Special> expected;
            switch (sim::tactical::ability_kind(ability.type)) {
            case Kind::energy_weapon: expected = Special::energy_weapon; break;
            case Kind::tractor_beam: expected = Special::tractor_beam; break;
            case Kind::leech_shields: expected = Special::leech_shields; break;
            case Kind::super_laser: expected = Special::super_laser; break;
            case Kind::concentrate_fire: expected = Special::concentrate_fire; break;
            default: return false;
            }
            const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(), [&](const auto& special) {
                return special.kind == *expected && special.name == ability.gui_activated_ability_name;
            });
            if (handler != unit.special_abilities.end()) {
                if (handler->style != sim::tactical::SpecialActivationStyle::user_input)
                    report.note(unit.id, "GUI_Activated_Ability_Name", ability.gui_activated_ability_name,
                        "WAB-36: named handler retained with its authored activation style");
                return false;
            }
            report.note(unit.id, "GUI_Activated_Ability_Name", ability.gui_activated_ability_name,
                "WAB-36: targeted ability row skipped because its named handler is unresolved (" + ability.type + ")");
            return true;
        });
        for (const auto& ability : unit.abilities) {
            if (!iequals(ability.type, "FOW_REVEAL_PING") || ability.spawned_projectile_index >= tables.projectiles.size()) continue;
            const auto& spawned = tables.projectiles[ability.spawned_projectile_index];
            if (!spawned.reveal_range) report.note(unit.id, "Spawned_Object_Type", spawned.id,
                "WFP-02: spawn admitted without a bound REVEAL range");
        }
        for (const auto& special : unit.special_abilities) {
            if (special.kind == sim::tactical::SpecialAbilityKind::concentrate_fire && special.target_speed_decrease.raw() != 0)
                report.note(unit.id, "Target_Speed_Decrease_Percent", std::to_string(special.target_speed_decrease.raw()),
                    "WHE-25: concentrate-fire speed contribution retained (Q24)");
        }
    }
    tables.unresolved = std::move(report.unresolved);
    tables.notes = std::move(report.notes);
    for (auto& [path, file] : report.inputs) tables.inputs.push_back(std::move(file));
    tables.rebuild_unit_name_index();
    return core::Result<UnitTables>::success(std::move(tables));
}

core::Result<UnitTables> load_unit_tables(const LoadInput& input) {
    return load_tables(input, false);
}

bool authors_automatic_ability(const data::EffectiveObject& object, const sim::tactical::BattleDomain domain) {
    const auto* list = object.value("Abilities");
    if (list == nullptr) return false;
    return std::any_of(list->value.children.begin(), list->value.children.end(), [&](const data::XmlNode& handler) {
        return std::any_of(handler.children.begin(), handler.children.end(), [&](const data::XmlNode& field) {
            const auto style = trim(field.raw_text);
            return iequals(field.name, "Activation_Style") && !style.empty()
                && sim::tactical::automatic_ability_style(style, domain, true);
        });
    });
}

bool default_map_roots_cover(const data::Catalog& catalog, const std::span<const std::string> names) {
    // WBP-01 / WHZ-50/51: the ordinary map load already queues damageable hulls. Space props
    // are never placed forces. Squadrons can be rejected for malformed membership, and some
    // markers double as reinforcement points, so leave both to the full membership probe.
    Report discard;
    std::set<std::string> seen;
    for (const auto& name : names) {
        if (!seen.insert(lower(name)).second) continue;
        auto object = resolve(catalog, name, data::Category::game_object, name, "placed type", discard);
        if (!object) return false;
        const auto& type = object->effective->type_name;
        if (core::is_space_prop_element(type)) continue;
        if (iequals(type, "Marker") || iequals(type, "Squadron") || has_behavior(*object, "MARKER")
            || boolean(object->text("Is_Marker")).value_or(false)) return false;
        const auto hull = object->fixed("Tactical_Health", discard, false);
        if (!hull || hull->raw() <= 0 || !boolean(object->text("Collidable_By_Projectile_Living")).value_or(false))
            return false;
    }
    return true;
}

core::Result<UnitTables> load_space_placement_index(LoadInput input) {
    if (input.domain != sim::tactical::BattleDomain::space || input.campaign_scene) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::missing_input);
        diagnostic.message = "placement planning requires a standalone space battle";
        return core::Result<UnitTables>::failure(std::move(diagnostic));
    }
    // No model lookups, prefetch offers, file digests or cache writes on the planning path.
    input.model = {};
    input.model_hint = {};
    input.model_taken = {};
    input.model_skipped = {};
    input.digest = {};
    return load_tables(input, true);
}

std::string_view to_string(const UnitKind kind) noexcept {
    switch (kind) {
    case UnitKind::station: return "station";
    case UnitKind::ship: return "ship";
    case UnitKind::squadron: return "squadron";
    case UnitKind::craft: return "craft";
    }
    return "ship";
}

std::string_view to_string(const HardpointType type) noexcept {
    for (const auto& [name, value] : hardpoint_types) {
        if (value == type) return name;
    }
    return "unknown";
}

} // namespace eawr::units
