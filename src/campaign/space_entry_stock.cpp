#include "eawr/script/program_identity.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/campaign/standalone_replay.hpp"
#include "eawr/campaign/space_maps.hpp"
#include "eawr/campaign/space_rules.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/core/beside.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/platform/model_facts.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/revised_fixes.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/units/population.hpp"
#include "eawr/units/simulation_model.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "../script/foc/ai_data.hpp"
#include "battle_return_internal.hpp"

#include <algorithm>
#include <array>
#include <future>
#include <map>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace eawr::campaign {
std::vector<core::ContentLayerIdentity> prepared_content_layers(std::span<const std::string> ordered_layers,
    std::span<const core::ContentInputReceipt> inputs) {
    std::map<std::string, std::map<std::string, std::string>> grouped;
    for (const auto& input : inputs) {
        auto path = vfs::canonicalize(input.logical_path);
        if (!path || std::find(ordered_layers.begin(), ordered_layers.end(), input.layer_id) == ordered_layers.end()
            || input.sha256.size() != 64 || !std::all_of(input.sha256.begin(), input.sha256.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) throw std::runtime_error("prepared input receipt is unavailable: " + input.logical_path);
        // Keep every physical receipt for local read verification. Peers compare the merged
        // settings in the XML digest (campaign) or room digest (skirmish).
        if (path.value() == units::revised_fixes_path) continue;
        const auto [at, inserted] = grouped[input.layer_id].emplace(path.value(), input.sha256);
        if (!inserted && at->second != input.sha256)
            throw std::runtime_error("content changed between preparation reads: " + path.value());
    }
    std::vector<core::ContentLayerIdentity> result;
    for (const auto& layer : ordered_layers) {
        std::vector<std::uint8_t> bytes;
        const auto word = [&](std::uint64_t value) {
            for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
        };
        const auto field = [&](std::string_view value) { word(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); };
        field("eawr-prepared-content-layer-v1"); word(grouped[layer].size());
        for (const auto& [path, digest] : grouped[layer]) { field(path); field(digest); }
        // This local source key is diagnostic metadata only; the wire strips installation prefixes before display.
        result.push_back({layer, core::sha256(bytes)});
    }
    return result;
}

bool stock_name_skippable(const core::Diagnostic& error) {
    // CGS-22: a name that resolves to nothing is a null reference, whether its variant base is absent or the name itself is
    // defined in no loaded object file (a mod's file the manifest never lists).
    return error.code == data::diagnostic_codes::variant_missing_base || error.code == data::diagnostic_codes::object_not_found;
}
namespace {
std::string key(std::string_view value);
core::LoadNote unresolved_name_note(const data::Catalog&, const core::Diagnostic&, const std::string&, std::string_view);
}
bool StockNameSkips::contains(const std::string_view name) const { return names.contains(key(name)); }
namespace {
constexpr std::array<sim::tactical::AiLevel, 3> mp_levels{
    sim::tactical::AiLevel::easy, sim::tactical::AiLevel::normal, sim::tactical::AiLevel::hard};
// The CGS-26 stock names of the three levels, the same fallback a single-player start uses.
constexpr std::array<std::string_view, 3> mp_stock_entries{"Easy_Default", "Normal_Default", "Hard_Default"};
bool same_entry(const std::string_view a, const std::string_view b) { return !a.empty() && key(a) == key(b); }
// The entries a player type runs at per level, as the runtime finds them: an entry whose adjustment the mounted
// difficulty data does not define is left out (the runtime would play it as the engine default).
MpLevelEntries mp_type_entries(const script::foc::AiDifficultyTable* table, const std::string_view type) {
    return table ? table->level_entries(type) : MpLevelEntries{};
}
std::size_t mp_level_index(const sim::tactical::AiLevel level) {
    return level == sim::tactical::AiLevel::easy ? 0U : level == sim::tactical::AiLevel::hard ? 2U : 1U;
}
}
MpAgreedLevel agreed_mp_level(const std::string_view agreed_entry, const MpLevelEntries& campaign_entries,
    const std::span<const MpLevelEntries> type_entries) {
    for (std::size_t i = 0; i < mp_levels.size(); ++i)
        if (same_entry(campaign_entries[i], agreed_entry)) return {mp_levels[i], false};
    std::optional<std::size_t> unique;
    bool disagree = false;
    for (const auto& entries : type_entries) for (std::size_t i = 0; i < mp_levels.size(); ++i) {
        if (!same_entry(entries[i], agreed_entry)) continue;
        if (unique && *unique != i) disagree = true;
        unique = i;
    }
    if (unique && !disagree) return {mp_levels[*unique], false};
    for (std::size_t i = 0; i < mp_levels.size(); ++i)
        if (same_entry(mp_stock_entries[i], agreed_entry)) return {mp_levels[i], false};
    return {sim::tactical::AiLevel::normal, true};
}
MpAiDifficulty choose_mp_ai_difficulty(const MpLevelEntries& type_entries, const sim::tactical::AiLevel agreed) {
    const auto at = mp_level_index(agreed);
    if (!type_entries[at].empty()) return {agreed, type_entries[at], MpAiDifficulty::Source::level_entry};
    if (!type_entries[1].empty()) return {sim::tactical::AiLevel::normal, type_entries[1], MpAiDifficulty::Source::normal_entry};
    return {agreed, {}, MpAiDifficulty::Source::engine_default};
}
core::Result<std::optional<data::EffectiveObject>> resolve_stock_name(const data::Catalog& catalog, const std::string_view name,
    const data::Category category, const std::string_view tag, StockNameSkips& skips) {
    using Out = core::Result<std::optional<data::EffectiveObject>>;
    auto resolved = catalog.resolve(name, category);
    if (resolved) return Out::success(std::optional<data::EffectiveObject>(std::move(resolved).value()));
    if (!stock_name_skippable(resolved.error())) return Out::failure(resolved.error());
    // One note per name, however many sites ask for it.
    if (skips.names.insert(key(name)).second) skips.notes.push_back(unresolved_name_note(catalog, resolved.error(), std::string(name), tag));
    return Out::success(std::optional<data::EffectiveObject>{});
}
namespace {
namespace gc = sim::galactic;
namespace tt = sim::tactical;
// Detail timers (presentation only, never read by the simulation; --eawr-load-detail): where the space-entry unit-table
// block goes. The load thread and the model reader threads each own a recording; the marks carry its phase costs.
void mark_unit_table_profile(const core::load_profile::Recording& recording, const std::string& prefix) {
    for (std::size_t i = 0; i < core::load_profile::names.size(); ++i) {
        const auto& cost = recording.costs[i];
        if (cost.calls == 0) continue;
        core::gc_load::trace.mark(prefix + ".profile." + std::string(core::load_profile::names[i]) + "=excl_ms:"
            + std::to_string(cost.exclusive_ms) + ".incl_ms:" + std::to_string(cost.inclusive_ms) + ".calls:" + std::to_string(cost.calls)
            + ".io_bytes:" + std::to_string(recording.io_read_bytes[i]));
    }
    for (std::size_t i = 0; i < core::load_profile::counter_names.size(); ++i)
        if (recording.counters[i] != 0)
            core::gc_load::trace.mark(prefix + ".counter." + std::string(core::load_profile::counter_names[i]) + "=" + std::to_string(recording.counters[i]));
}
using sim::math::Fixed;
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic d; d.code = std::string(tt::diagnostic_codes::invalid_setup);
    d.message = "stock space entry: " + std::move(message);
    return core::Result<T>::failure(std::move(d));
}
std::string key(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    std::string out(value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1));
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
// CGS-22: an object type the stock content names but that cannot be loaded (its variant base is absent, CGS-13) is a
// null reference: it is left out and listed with its defining layer, file and line; preparation continues.
core::LoadNote unresolved_name_note(const data::Catalog& catalog, const core::Diagnostic& error, const std::string& name,
    std::string_view tag) {
    core::LoadNote note;
    note.code = error.code;
    note.classification = core::LoadCategory::unknown_degrade;
    note.object = name;
    note.tag = std::string(tag);
    note.authored_value = name;
    note.action = core::LoadAction::skipped_object;
    note.effective_value = "left out";
    note.diagnostic_code = error.code;
    note.message = error.message;
    if (const auto* definition = catalog.find(name, data::Category::game_object)) {
        note.layer.mod_id = definition->root.source.layer_id;
        note.file = definition->root.source.logical_path;
        note.line = definition->root.source.line;
    } else {
        if (error.logical_path) note.file = *error.logical_path;
        note.line = error.line;
    }
    return note;
}
std::string text(const data::EffectiveObject& object, std::string_view tag) {
    const auto* value = object.value(tag);
    if (!value) return {};
    data::tag_trace::used(value->value);
    const auto& raw = value->value.raw_text;
    const auto first = raw.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string{} : raw.substr(first, raw.find_last_not_of(" \t\r\n") - first + 1);
}
std::vector<std::string> tokens(std::string_view value) {
    std::vector<std::string> result;
    while (!value.empty()) {
        const auto first = value.find_first_not_of(" ,\t\r\n");
        if (first == std::string_view::npos) break;
        value.remove_prefix(first);
        const auto end = value.find_first_of(" ,\t\r\n");
        result.emplace_back(value.substr(0, end));
        if (end == std::string_view::npos) break;
        value.remove_prefix(end);
    }
    return result;
}
bool behavior(const units::GalacticType& type, std::string_view name) {
    for (const auto* rows : {&type.behavior, &type.space_behavior})
        if (std::any_of(rows->begin(), rows->end(), [&](const auto& row) { return key(row) == key(name); })) return true;
    return false;
}
core::Result<std::string> map_path(std::string name) {
    if (name.empty()) return fail<std::string>("generic map selection producer is unavailable (WGT-55/56)");
    if (!key(name).starts_with("DATA/ART/MAPS/")) name = "Data/Art/Maps/" + name;
    return vfs::canonicalize(name);
}
void add_type_root(const units::UnitTables& raw, tt::TypeId id, std::set<std::string>& roots) {
    for (const auto& type : raw.units) if (battle::type_id(type.id) == id) { roots.insert(key(type.id)); return; }
}
// WGT-84: a pad child needs the construction that makes its type, also when no pad's build list names that construction any more.
void add_construction_roots(const units::UnitTables& raw, const std::set<tt::TypeId>& children, std::set<std::string>& roots) {
    if (children.empty()) return;
    for (const auto& type : raw.units)
        if (type.under_construction && !type.constructed_type.empty() && children.contains(battle::type_id(type.constructed_type)))
            roots.insert(key(type.id));
}
std::set<std::string> record_roots(const units::UnitTables& raw, const ConflictRecord& record,
    const std::map<std::string, std::vector<std::string>>& story_types = {}) {
    std::set<std::string> roots;
    if (!record.story_plot.empty())
        if (const auto story = story_types.find(gc::story::upper(record.story_plot)); story != story_types.end())
            for (const auto& name : story->second) if (raw.find(name)) roots.insert(key(name));
    for (const auto& force : record.forces) if (force.role != ForceRole::retained) {
        add_type_root(raw, force.tactical_type ? force.tactical_type : force.type, roots);
        if (force.purchase_type) add_type_root(raw, force.purchase_type, roots);
    }
    const auto carried = [&](auto&& self, const auto& children) -> void {
        for (const auto& child : children) { add_type_root(raw, child.type_id, roots); self(self, child.members); }
    };
    for (const auto& unit : record.tactical.units) {
        add_type_root(raw, unit.type_id, roots);
        if (unit.purchase_type) add_type_root(raw, unit.purchase_type, roots);
        carried(carried, unit.contained);
    }
    std::set<tt::TypeId> standing;
    for (const auto& unit : record.tactical.units) standing.insert(unit.type_id);
    if (std::any_of(raw.units.begin(), raw.units.end(), [&](const auto& type) { return type.build_pad && standing.contains(battle::type_id(type.id)); }))
        add_construction_roots(raw, standing, roots);
    if (record.tactical.campaign) {
        for (const auto& reserve : record.tactical.campaign->reserves) {
            add_type_root(raw, reserve.type, roots);
            if (reserve.purchase_type) add_type_root(raw, reserve.purchase_type, roots);
            carried(carried, reserve.contained);
        }
        for (const auto& upgrade : record.tactical.campaign->upgrades) add_type_root(raw, upgrade.type, roots);
    }
    return roots;
}
// SSU-09 (#8454): Find_Object_Type in a GC battle answers every declared game object type, as in a skirmish (the original
// searches its whole loaded type table in every mode). The campaign's raw tables load the types the mounted scripts name
// after their own closure (one scan, handed to the loader), and mark_script_lookup_types lists as their `script_named`
// every loaded type among those names, also the ones the campaign's closure reached anyway: a battle whose own closure
// does not reach one adds it as a lookup-only type (reachable_tables). Only the battle tables reach rosters and rules.
// So on these RAW tables `script_named` means "named by the mounted scripts" (some are also reached by XML); on a battle's
// tables it keeps the loader's meaning, "here only because a script names it" (lookup-only).
std::optional<units::ScriptTypeNames> script_lookup_scan(const vfs::Vfs& filesystem, units::LoadInput& load) {
    core::gc_load::Scope scan_scope("prep.space_entry.script_type_scan");
    auto scanned = units::script_type_names(filesystem, false, load.catalog);
    load.script_named_types = true;
    // On a failure the loader scans again and reports it as a missing input; the caller hands the names to the loader.
    if (!scanned) return std::nullopt;
    return std::move(scanned).value();
}
// WST-45: the story candidates the campaign's unit load takes: not a type a campaign map places, which stays that map's
// object. The campaign's maps share one set of tables, and a placed type that is a unit there is a unit on its own map too.
std::vector<std::string> unplaced_story_lookups(const std::vector<std::string>& candidates, const std::vector<std::string>& placed) {
    std::set<std::string> skipped;
    for (const auto& name : placed) skipped.insert(key(name));
    std::vector<std::string> out;
    for (const auto& name : candidates) if (!skipped.contains(key(name))) out.push_back(name);
    return out;
}
void mark_script_lookup_types(units::UnitTables& raw, const std::optional<units::ScriptTypeNames>& scanned) {
    if (!scanned) return;
    std::set<std::string> wanted;
    for (const auto& name : scanned->names) wanted.insert(key(name));
    for (const auto& name : scanned->candidates) wanted.insert(key(name)); // #9138: the loader loaded the declared ones
    raw.script_named.clear();
    for (const auto& unit : raw.units) if (wanted.contains(key(unit.id))) raw.script_named.push_back(unit.id);
    std::sort(raw.script_named.begin(), raw.script_named.end());
    raw.script_named.erase(std::unique(raw.script_named.begin(), raw.script_named.end()), raw.script_named.end());
}
// Admission and diagnostics walk the same type names thousands of times. Keep the
// first matching row, including key()'s whitespace folding, for the whole batch.
struct Reachability final {
    const units::UnitTables& tables;
    std::map<std::string, std::uint32_t> indices;
    explicit Reachability(const units::UnitTables& raw) : tables(raw) {
        for (std::uint32_t i = 0; i < raw.units.size(); ++i) indices.emplace(key(raw.units[i].id), i);
    }
};
enum class Closure { battle, diagnostics, admission, debug };
core::Result<units::UnitTables> reachable_tables(const Reachability& source,
    std::set<std::string> roots, const std::vector<battle::MapPlacement>& placements, bool check_capabilities,
    Closure use = Closure::battle, bool story = false,
    const std::vector<std::string>* debug_types = nullptr) {
    using Result = core::Result<units::UnitTables>;
    const auto& raw = source.tables;
    const auto& indices = source.indices;
    std::set<std::string> objects;
    for (const auto& p : placements) {
        if (!p.map_load_spawns.empty()) {
            for (const auto& candidate : p.map_load_spawns)
                if (raw.find(candidate.type)) roots.insert(key(candidate.type));
            continue;
        }
        if (p.marker) continue;
        objects.insert(key(p.type));
        if (raw.find(p.type)) roots.insert(key(p.type));
    }
    std::set<std::uint32_t> selected, projectiles;
    // What the current walk added, so a lookup walk that is refused can be taken back whole.
    std::vector<std::uint32_t> fresh_units, fresh_projectiles;
    std::vector<std::string> pending(roots.begin(), roots.end());
    const auto append = [&](const std::string& name) { if (!name.empty()) pending.push_back(key(name)); };
    const auto projectile = [&](std::uint32_t index) {
        if (index != units::no_index && index < raw.projectiles.size() && projectiles.insert(index).second) fresh_projectiles.push_back(index);
    };
    const auto walk = [&]() -> std::optional<std::string> {
        for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
            const auto at = indices.find(pending[cursor]);
            if (at == indices.end()) return "reachable type is not prepared: " + pending[cursor];
            if (!selected.insert(at->second).second) continue;
            fresh_units.push_back(at->second);
            const auto& unit = raw.units[at->second];
            append(unit.deployed_space_type); append(unit.constructed_type); append(unit.replenish_team);
            append(unit.production.next_level); append(unit.production.next_upgrade);
            for (const auto& member : unit.members) append(member.craft);
            if (unit.creates_carried_heroes) for (const auto& member : unit.company_members)
                if (member.named_hero || member.generic_hero) append(member.type);
            if (unit.spawner) {
                for (const auto* rows : {&unit.spawner->starting, &unit.spawner->reserves}) for (const auto& row : *rows) if (row.count != 0) append(row.squadron);
                for (unsigned tech = 0; tech < 6; ++tech) for (const auto* rows : {&unit.spawner->campaign_starting[tech], &unit.spawner->campaign_reserves[tech]})
                    for (const auto& row : *rows) if (row.count != 0) append(row.squadron);
            }
            // This battle uses the campaign purchasing consumer, not skirmish menus.
            for (const auto& group : unit.production.buildable_campaign) for (const auto& name : group.types) append(name);
            if (unit.buzz_droids) append(unit.buzz_droids->object_type);
            if (unit.team_buzz_droids) append(unit.team_buzz_droids->object_type);
            // DS-10: a dying object creates its destruction survivors, so their types are battle content.
            for (const auto& survivor : unit.destruction_survivors)
                if (survivor.type_index < raw.units.size()) append(raw.units[survivor.type_index].id);
            if (unit.weapon) {
                projectile(unit.weapon->projectile_index); projectile(unit.weapon->charged_projectile_index);
            }
            for (const auto& hp : unit.hardpoints) if (hp.weapon) {
                projectile(hp.weapon->projectile_index); projectile(hp.weapon->charged_projectile_index);
            }
            if (unit.cluster_bomb) projectile(unit.cluster_bomb->projectile_index);
            for (const auto* abilities : {&unit.abilities, &unit.team_abilities}) for (const auto& ability : *abilities) {
                projectile(ability.projectile_index); projectile(ability.spawned_projectile_index);
                if (ability.spawned_game_object) append(ability.spawned_object); // WFP-02 (#10210)
                if (key(ability.type) == "BARRAGE") append("Dummy_Barrage_Target");
            }
            for (const auto index : unit.death_projectile_indices) projectile(index);
            projectile(unit.retreat_self_destruct_index);
            if (check_capabilities) if (auto error = units::collision_capability_error(unit)) return error;
        }
        return std::nullopt;
    };
    if (auto error = walk()) return fail<units::UnitTables>(*error);
    // RFL-03/05: seeded offsets and post-aim extensions share the ordinary rocket consumer; an absent input takes
    // the object-type default (ML-54), an authored non-positive one stays invalid.
    const auto invalid_rocket = [&](std::uint32_t index) {
        const auto& p = raw.projectiles[index];
        return key(p.category) == "ROCKET" && p.rocket_curve_distance.value_or(Fixed::from_raw(units::rocket_default_curve_distance * Fixed::scale)) <= Fixed{};
    };
    std::string invalid_rockets;
    if (check_capabilities) for (const auto index : projectiles) if (invalid_rocket(index)) {
        if (!invalid_rockets.empty()) invalid_rockets += ", ";
        invalid_rockets += raw.projectiles[index].id;
    }
    if (!invalid_rockets.empty())
        return fail<units::UnitTables>("reachable projectiles need positive rocket curve distance (RFL-03): " + invalid_rockets);
    if (use == Closure::diagnostics) return Result::success({});
    // SSU-09 (#8454): the battle's Find_Object_Type answers the types the mounted scripts name (raw.script_named, see
    // mark_script_lookup_types) also when this battle's forces, map and production do not reach them: each is added after
    // the closure above with what it reaches itself (walked in name order; the result lists them after the ordinary types,
    // in load order) and stays lookup-only (`script_named` of the result). A lookup type this battle cannot stage (its
    // closure is not prepared or fails a capability) is left out of this battle only; the campaign's type refusals already
    // name it. Capability-checked content only: the possible-forces view and the per-type diagnostics take no lookups.
    // WST-45: a story battle then adds its story lookups (raw.story_named) the same way.
    std::set<std::uint32_t> lookup_units;
    const std::set<std::uint32_t> ordinary_projectiles = projectiles;
    // a battle that permits debug commands (the console's spawn) also lists `debug_types` (admit_debug_types) among the
    // lookup-only types, so a debug creation is not limited to the closure this battle's own forces and menus reach (a galactic
    // tech level's units). They stay lookup-only: no roster, victory or rule list takes them in.
    std::vector<std::string> lookup_names;
    if (check_capabilities && use == Closure::battle) {
        lookup_names = raw.script_named;
        if (story) lookup_names.insert(lookup_names.end(), raw.story_named.begin(), raw.story_named.end());
    }
    if (check_capabilities && debug_types) lookup_names.insert(lookup_names.end(), debug_types->begin(), debug_types->end());
    std::sort(lookup_names.begin(), lookup_names.end());
    lookup_names.erase(std::unique(lookup_names.begin(), lookup_names.end()), lookup_names.end());
    for (const auto& name : lookup_names) {
        const auto at = indices.find(key(name));
        if (at == indices.end() || selected.contains(at->second)) continue;
        fresh_units.clear(); fresh_projectiles.clear();
        pending.assign(1, key(name));
        bool refused = walk().has_value();
        if (!refused) refused = std::any_of(fresh_projectiles.begin(), fresh_projectiles.end(), invalid_rocket);
        if (refused) {
            for (const auto index : fresh_units) selected.erase(index);
            for (const auto index : fresh_projectiles) projectiles.erase(index);
            continue;
        }
        lookup_units.insert(fresh_units.begin(), fresh_units.end());
    }
    units::UnitTables out; out.campaign_scene = true; out.campaign_ability_locks = raw.campaign_ability_locks;
    out.campaign_multiplayer = raw.campaign_multiplayer;
    out.ai_credit_multiplier = raw.ai_credit_multiplier; out.pad_ai_build_multiplier = raw.pad_ai_build_multiplier;
    out.pad_neutral_factions = raw.pad_neutral_factions; out.priority_sets = raw.priority_sets;
    out.categories = raw.categories; out.properties = raw.properties; out.constants = raw.constants;
    out.constants_file = raw.constants_file; out.constant_sources = raw.constant_sources; // #9052: note provenance
    // The strict lookup probe consumes only session_content. It never publishes
    // a table, hashes its files or reports the raw loader's issue lists.
    if (use != Closure::admission) out.inputs = raw.inputs;
    out.units.reserve(selected.size());
    out.projectiles.reserve(projectiles.size());
    std::map<std::uint32_t, std::uint32_t> unit_remap, projectile_remap;
    // SSU-09: the ordinary closure keeps its order and indices; the lookup-only types follow it, as in a skirmish load.
    for (const bool lookup : {false, true}) for (const auto index : selected) if (lookup_units.contains(index) == lookup) {
        unit_remap.emplace(index, static_cast<std::uint32_t>(out.units.size())); out.units.push_back(raw.units[index]);
        if (lookup) out.script_named.push_back(raw.units[index].id);
    }
    std::sort(out.script_named.begin(), out.script_named.end());
    for (const bool lookup : {false, true}) for (const auto index : projectiles) if (ordinary_projectiles.contains(index) != lookup) {
        const auto& p = raw.projectiles[index];
        projectile_remap.emplace(index, static_cast<std::uint32_t>(out.projectiles.size())); out.projectiles.push_back(p);
    }
    if (!out.script_named.empty()) {
        // SSU-09: the damage and armor names only the lookup-only types (and the projectiles only they reach) use are
        // indexed after the others (damage_type_index), so the ordinary content keeps its indices.
        const auto add = [](std::set<std::string>& names, const std::string_view value) {
            if (value.empty()) return;
            std::string lower(value);
            for (auto& c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            names.insert(std::move(lower));
        };
        std::set<std::string> damage, armor, ordinary_damage, ordinary_armor;
        for (const auto index : selected) {
            const auto& unit = raw.units[index];
            const bool ordinary = !lookup_units.contains(index);
            for (auto* names : {&armor, ordinary ? &ordinary_armor : &armor}) {
                add(*names, unit.armor_type); add(*names, unit.shield_armor_type);
                // AB-73: an ability's armor type is indexed as in a skirmish load.
                for (const auto* rows : {&unit.abilities, &unit.team_abilities})
                    for (const auto& ability : *rows) add(*names, units::ability_armor_name(ability));
            }
            for (auto* names : {&damage, ordinary ? &ordinary_damage : &damage}) {
                add(*names, unit.damage_type);
                if (unit.weapon) add(*names, unit.weapon->damage_type);
                for (const auto& hardpoint : unit.hardpoints) if (hardpoint.weapon) add(*names, hardpoint.weapon->damage_type);
            }
        }
        for (const auto index : projectiles) {
            add(damage, raw.projectiles[index].damage_type);
            if (ordinary_projectiles.contains(index)) add(ordinary_damage, raw.projectiles[index].damage_type);
        }
        for (const auto& name : damage) if (!ordinary_damage.contains(name)) out.lookup_only_damage_types.push_back(name);
        for (const auto& name : armor) if (!ordinary_armor.contains(name)) out.lookup_only_armor_types.push_back(name);
    }
    const auto remap = [](std::uint32_t& index, const auto& mapping) {
        if (index == units::no_index) return;
        const auto at = mapping.find(index); index = at == mapping.end() ? units::no_index : at->second;
    };
    for (auto& unit : out.units) {
        if (unit.weapon) {
            remap(unit.weapon->projectile_index, projectile_remap); remap(unit.weapon->charged_projectile_index, projectile_remap);
        }
        for (auto& hp : unit.hardpoints) if (hp.weapon) {
            remap(hp.weapon->projectile_index, projectile_remap); remap(hp.weapon->charged_projectile_index, projectile_remap);
        }
        if (unit.cluster_bomb) remap(unit.cluster_bomb->projectile_index, projectile_remap);
        for (auto* abilities : {&unit.abilities, &unit.team_abilities}) for (auto& ability : *abilities) {
            remap(ability.projectile_index, projectile_remap); remap(ability.spawned_projectile_index, projectile_remap);
        }
        for (auto& index : unit.death_projectile_indices) remap(index, projectile_remap);
        remap(unit.retreat_self_destruct_index, projectile_remap);
        remap(unit.alternate_projectile_index, projectile_remap); // land-only reader; never a stale position
        for (auto& member : unit.members) remap(member.craft_index, unit_remap);
        for (auto& survivor : unit.destruction_survivors) remap(survivor.type_index, unit_remap); // DS-10
        if (unit.spawner) {
            for (auto* rows : {&unit.spawner->starting, &unit.spawner->reserves}) for (auto& row : *rows) remap(row.squadron_index, unit_remap);
            for (unsigned tech = 0; tech < 6; ++tech) for (auto* rows : {&unit.spawner->campaign_starting[tech], &unit.spawner->campaign_reserves[tech]})
                for (auto& row : *rows) remap(row.squadron_index, unit_remap);
        }
    }
    if (use == Closure::admission) return Result::success(std::move(out));
    for (const auto& obstacle : raw.obstacles) if (objects.contains(key(obstacle.id))) out.obstacles.push_back(obstacle);
    const auto keep_issue = [&](const auto& issue) { return roots.contains(key(issue.owner)) || objects.contains(key(issue.owner)) || (indices.contains(key(issue.owner))
        && selected.contains(indices.at(key(issue.owner)))); };
    for (const auto& issue : raw.unresolved) if (keep_issue(issue)) out.unresolved.push_back(issue);
    for (const auto& issue : raw.notes) if (keep_issue(issue)) out.notes.push_back(issue);
    return Result::success(std::move(out));
}
// the types a debug creation may name in a battle that permits debug commands: every type of the campaign's raw tables
// whose own closure binds as lookup-only battle content together with the others (one bound table, a skipped type dropped and the
// rest bound again strictly), so an unbindable mod type never keeps a battle from starting. A function of the raw tables alone, so
// every peer of a campaign derives the same list. Empty when the whole set cannot be bound.
constexpr std::size_t debug_admission_budget = 160; // set builds; the first build of a clean set is one
// Why a set of types cannot all be debug-spawn lookups: bound together with what they reach they build content as strictly as a battle's
// own content builds, and the tactical session accepts that content (ability and combat tables).
std::optional<core::Diagnostic> debug_set_refusal(const units::UnitTables& raw, const std::vector<std::string>& names) {
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    auto bound = reachable_tables(Reachability(raw), {}, {}, true, Closure::debug, false, &names);
    if (!bound) return bound.error();
    auto content = skirmish::session_content(bound.value(), {}, policy);
    if (!content) return content.error();
    if (auto valid = tt::validate_abilities(content.value().abilities); !valid) return valid.error();
    if (auto valid = tt::validate_combat(content.value().combat); !valid) return valid.error();
    return std::nullopt;
}
// the types a debug creation may name in a battle that permits debug commands: every type of the campaign's raw tables that binds as
// lookup-only battle content, so a type that cannot bind never keeps a battle from starting (retail builds no type a battle does not
// use). A function of the raw tables alone, so every peer of a campaign derives the same list.
std::vector<std::string> admit_debug_types(const units::UnitTables& raw, std::vector<core::LoadNote>* notes = nullptr) {
    std::vector<std::string> names;
    names.reserve(raw.units.size());
    for (const auto& unit : raw.units) names.push_back(unit.id);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return admit_by_halves(std::move(names), [&](const std::vector<std::string>& set) { return debug_set_refusal(raw, set); },
        debug_admission_budget, notes);
}
} // namespace

std::vector<std::string> campaign_type_names(const std::vector<std::string>& names, const data::Catalog* catalog,
    std::vector<core::LoadNote>* notes) {
    std::vector<std::string> out;
    out.reserve(names.size());
    std::map<std::string, std::string> first; // folded name -> the first spelling met
    for (const auto& name : names) {
        const auto folded = key(name);
        if (folded.empty() || name.size() > std::numeric_limits<std::uint16_t>::max() || name.find('\0') != std::string::npos) {
            if (notes) {
                core::LoadNote note;
                note.code = "campaign_type_name_left_out";
                note.object = name.substr(0, 128);
                note.authored_value = note.object;
                note.action = core::LoadAction::skipped_object;
                note.message = "a type name of " + std::to_string(name.size()) + " bytes names no object type and is left out";
                notes->push_back(std::move(note));
            }
            continue;
        }
        const auto* declared = catalog ? catalog->find(name, data::Category::game_object) : nullptr;
        const auto [at, added] = first.emplace(folded, name);
        if (added) {
            out.push_back(declared ? declared->id : name);
        } else if (notes && at->second != name) {
            core::LoadNote note;
            note.code = "campaign_type_name_spellings";
            note.object = declared ? declared->id : at->second;
            note.authored_value = declared && declared->id == name ? at->second : name;
            note.action = core::LoadAction::accepted;
            note.effective_value = note.object;
            note.message = "type '" + note.object + "' is also written '" + note.authored_value
                + "'; names ignore case, so both mean this one type";
            notes->push_back(std::move(note));
        }
    }
    return out;
}

tt::ReplayNativeScene native_scene_selection(const units::LoadInput& source, const units::UnitTables& battle) {
    tt::ReplayNativeScene scene;
    scene.multiplayer = battle.campaign_multiplayer;
    scene.source_types = campaign_type_names(source.types, nullptr, nullptr);
    scene.source_obstacles = campaign_type_names(source.obstacles, nullptr, nullptr);
    // SSU-09: the lookup-only types are not roots: the replay's load adds them after the closure again, as the battle did.
    for (const auto& type : battle.units) if (!battle.is_script_named(type.id)) scene.battle_types.push_back(type.id);
    scene.battle_types = campaign_type_names(scene.battle_types, nullptr, nullptr);
    return scene;
}

namespace {
// A conflict's battle tables: the closure of its roots (and `extra` ones), then its lookups; a story battle (a battle with a
// mission plot) also takes the story lookups (WST-45).
core::Result<units::UnitTables> conflict_tables(const units::UnitTables& raw, const ConflictRecord& record,
    const std::map<std::string, std::vector<std::string>>& story_types, const std::vector<battle::MapPlacement>& placements,
    const std::set<std::string>& extra = {}, const std::vector<std::string>* debug_types = nullptr) {
    auto roots = record_roots(raw, record, story_types);
    roots.insert(extra.begin(), extra.end());
    return reachable_tables(Reachability(raw), std::move(roots), placements, true, Closure::battle, !record.story_plot.empty(), debug_types);
}
} // namespace

core::Result<units::UnitTables> native_scene_tables(const units::UnitTables& source,
    const tt::ReplayNativeScene& scene, const std::vector<battle::MapPlacement>& placements, const bool story,
    const bool debug_types) {
    if (!source.campaign_scene || source.campaign_multiplayer != scene.multiplayer)
        return fail<units::UnitTables>("standalone replay requires the recorded campaign content mode");
    std::set<std::string> roots;
    for (const auto& name : scene.battle_types) roots.insert(key(name));
    if (debug_types) {
        const auto names = admit_debug_types(source);
        return reachable_tables(Reachability(source), std::move(roots), placements, true, Closure::battle, story, &names);
    }
    return reachable_tables(Reachability(source), std::move(roots), placements, true, Closure::battle, story);
}

namespace {
// DG-36, FD-10: the full walk has checked every mesh's coordinate capability.
// The strict bind below needs the mesh metadata and its exact axis bounds for
// the grid and broad radius. Placement only scales and turns by a quarter turn,
// so the triangles attaining the six extrema suffice. Keep them on the temporary
// admission copy only. A battle always builds its trees from the original mesh.
void retain_admission_bounds(units::IndexedCollisionTriangles& triangles) {
    if (triangles.size() <= 6) return;
    std::array<std::size_t, 6> extrema{};
    auto low = triangles[0][0], high = low;
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        for (const auto& point : triangles[i]) {
            if (point.x < low.x) { low.x = point.x; extrema[0] = i; }
            if (point.y < low.y) { low.y = point.y; extrema[1] = i; }
            if (point.z < low.z) { low.z = point.z; extrema[2] = i; }
            if (point.x > high.x) { high.x = point.x; extrema[3] = i; }
            if (point.y > high.y) { high.y = point.y; extrema[4] = i; }
            if (point.z > high.z) { high.z = point.z; extrema[5] = i; }
        }
    }
    std::sort(extrema.begin(), extrema.end());
    std::vector<units::Vec3> points;
    std::vector<units::IndexedCollisionTriangles::Indices> indices;
    for (auto it = extrema.begin(), end = std::unique(extrema.begin(), extrema.end()); it != end; ++it) {
        const auto first = static_cast<std::uint32_t>(points.size());
        const auto row = triangles[*it];
        points.insert(points.end(), row.begin(), row.end());
        indices.push_back({first, first + 1, first + 2});
    }
    triangles = units::IndexedCollisionTriangles(std::move(points), std::move(indices));
}
// Why lookup types cannot join a battle: the types and what they reach, bound as strictly as any battle content binds.
std::optional<core::Diagnostic> lookup_refusal(const Reachability& source, std::set<std::string> names) {
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    auto alone = reachable_tables(source, std::move(names), {}, true, Closure::admission);
    if (!alone) return alone.error();
    for (auto& unit : alone.value().units) for (auto& mesh : unit.collision_meshes)
        retain_admission_bounds(mesh.triangles);
    if (auto bound = skirmish::session_content(alone.value(), {}, policy); !bound) return bound.error();
    return std::nullopt;
}
// The story candidates that bind: the whole set at once, a refused set split in halves down to the single types that do
// not bind, so stock content binds once and a type that cannot bind is still left out alone.
void admit_bound(const Reachability& source, const std::vector<std::string>& names, std::size_t first, std::size_t count,
    std::vector<std::string>& admitted) {
    if (count == 0) return;
    std::set<std::string> roots;
    for (std::size_t i = first; i < first + count; ++i) roots.insert(key(names[i]));
    if (!lookup_refusal(source, std::move(roots))) {
        admitted.insert(admitted.end(), names.begin() + static_cast<std::ptrdiff_t>(first),
            names.begin() + static_cast<std::ptrdiff_t>(first + count));
        return;
    }
    if (count == 1) return;
    admit_bound(source, names, first, count / 2, admitted);
    admit_bound(source, names, first + count / 2, count - count / 2, admitted);
}
} // namespace

void admit_script_lookup_types(units::UnitTables& raw, std::vector<core::LoadNote>* notes) {
    if (raw.script_named.empty()) return;
    core::gc_load::Scope admission_scope("prep.space_entry.script_lookup_admission");
    const Reachability source(raw);
    std::vector<std::string> admitted;
    for (const auto& name : raw.script_named) {
        const auto refusal = lookup_refusal(source, {key(name)});
        if (!refusal) { admitted.push_back(name); continue; }
        if (!notes) continue;
        core::LoadNote note;
        note.code = "EAWR-LOAD-0451";
        note.object = name;
        note.tag = "Find_Object_Type";
        note.authored_value = name;
        note.action = core::LoadAction::skipped_object;
        note.effective_value = "not found by GC battle scripts";
        note.diagnostic_code = refusal->code;
        note.message = "the scripts name unit type '" + name + "', whose data this content cannot bind, so GC battles leave it out "
            "of their lookups (SSU-09): " + refusal->message;
        notes->push_back(std::move(note));
    }
    raw.script_named = std::move(admitted);
}

void admit_destruction_survivor_types(units::UnitTables& raw, std::vector<core::LoadNote>* notes) {
    std::set<std::string> targets;
    for (const auto& unit : raw.units) for (const auto& survivor : unit.destruction_survivors)
        if (survivor.type_index < raw.units.size()) targets.insert(raw.units[survivor.type_index].id);
    if (targets.empty()) return;
    core::gc_load::Scope admission_scope("prep.space_entry.destruction_survivor_admission");
    // Each type is judged by its own closure, so one bad survivor does not take the types that list it with it.
    std::vector<std::vector<units::UnitType::DestructionSurvivor>> held;
    held.reserve(raw.units.size());
    for (auto& unit : raw.units) {
        held.push_back(std::move(unit.destruction_survivors));
        unit.destruction_survivors.clear();
    }
    const std::vector<std::string> names(targets.begin(), targets.end());
    std::vector<std::string> admitted;
    const Reachability source(raw);
    admit_bound(source, names, 0, names.size(), admitted);
    for (std::size_t index = 0; index < raw.units.size(); ++index) raw.units[index].destruction_survivors = std::move(held[index]);
    std::set<std::string> bound;
    for (const auto& name : admitted) bound.insert(key(name));
    std::set<std::string> refused;
    for (auto& unit : raw.units) for (auto& survivor : unit.destruction_survivors) {
        if (survivor.type_index >= raw.units.size() || bound.contains(key(raw.units[survivor.type_index].id))) continue;
        refused.insert(raw.units[survivor.type_index].id);
        survivor.type_index = units::no_index;
    }
    if (!notes) return;
    for (const auto& name : refused) {
        const auto refusal = lookup_refusal(source, {key(name)});
        core::LoadNote note;
        note.code = "EAWR-LOAD-0459";
        note.object = name;
        note.tag = "Destruction_Survivors";
        note.authored_value = name;
        note.action = core::LoadAction::skipped_object;
        note.effective_value = "not created in GC battles";
        if (refusal) note.diagnostic_code = refusal->code;
        note.message = "destruction survivor type '" + name + "' has data this content cannot bind, so GC battles create nothing "
            "for it (DS-10)" + (refusal ? ": " + refusal->message : std::string{});
        notes->push_back(std::move(note));
    }
}

// WST-45: the cut of the type table a solo campaign's story battles look up (standalone_replay.hpp says what it keeps).
std::vector<std::string> story_lookup_candidates(const data::Catalog& catalog) {
    std::set<std::string> seen;
    std::vector<std::string> out;
    for (const auto& definition : catalog.definitions()) {
        if (definition.category != data::Category::game_object) continue;
        const auto* winner = catalog.find(definition.id, data::Category::game_object);
        if (winner != &definition || !seen.insert(key(definition.id)).second) continue;
        const auto object = catalog.resolve_shared(definition.id, data::Category::game_object);
        if (!object) continue;
        const auto& effective = *object.value();
        if (!tokens(text(effective, "Squadron_Units")).empty()) { out.push_back(definition.id); continue; }
        if (text(effective, "Space_Model_Name").empty()) continue;
        if (data::retail::boolean(text(effective, "Is_Marker")).value_or(false)) continue;
        bool excluded = false;
        for (const auto tag : {std::string_view{"Behavior"}, std::string_view{"SpaceBehavior"}})
            for (const auto& row : tokens(text(effective, tag))) excluded = excluded || key(row) == "PROJECTILE" || key(row) == "PARTICLE";
        if (excluded) continue;
        const auto positive = [&](std::string_view tag) {
            const auto number = data::retail::leading_number(text(effective, tag));
            return number && number->value > Fixed{};
        };
        if (positive("Tactical_Health") || positive("Max_Speed")) out.push_back(definition.id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {
std::vector<std::string> bound_story_lookup_types(const units::UnitTables& raw, const std::vector<std::string>& candidates) {
    core::gc_load::Scope admission_scope("prep.space_entry.story_lookup_admission");
    std::set<std::string> wanted;
    for (const auto& name : candidates) wanted.insert(key(name));
    // A candidate no script names that cannot bind is no authored error: it is left out without a note.
    std::vector<std::string> loaded, admitted;
    for (const auto& unit : raw.units) if (wanted.contains(key(unit.id))) loaded.push_back(unit.id);
    admit_bound(Reachability(raw), loaded, 0, loaded.size(), admitted);
    std::sort(admitted.begin(), admitted.end());
    admitted.erase(std::unique(admitted.begin(), admitted.end()), admitted.end());
    return admitted;
}
} // namespace
void admit_story_lookup_types(units::UnitTables& raw, const std::vector<std::string>& candidates) {
    raw.story_named = bound_story_lookup_types(raw, candidates);
}

core::Result<platform::PreparedCampaignBattle> load_standalone_space_replay(
    const tt::TacticalReplay& replay, const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    using Result = core::Result<platform::PreparedCampaignBattle>;
    if (auto valid = tt::validate_replay(replay); !valid) return Result::failure(valid.error());
    if (!replay.setup.native_scene || !replay.setup.skirmish)
        return fail<platform::PreparedCampaignBattle>("standalone campaign replay lacks native scene metadata");
    const auto& metadata = *replay.setup.native_scene;
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load; load.campaign_scene = true; load.catalog = &catalog; load.filesystem = &filesystem;
    const auto scanned = script_lookup_scan(filesystem, load);
    if (scanned) load.scanned_script_names = &*scanned;
    load.model = cache.access().model; load.types = metadata.source_types; load.obstacles = metadata.source_obstacles;
    // WST-45: a story battle's replay loads the story lookups its solo campaign loaded, last, as the campaign did.
    std::vector<std::string> story_candidates, story_loads;
    if (replay.setup.story) {
        story_candidates = story_lookup_candidates(catalog);
        story_loads = unplaced_story_lookups(story_candidates, metadata.source_obstacles);
        load.story_lookup_names = &story_loads;
    }
    auto raw = units::load_unit_tables(load);
    if (!raw) return Result::failure(raw.error());
    mark_script_lookup_types(raw.value(), scanned);
    admit_destruction_survivor_types(raw.value(), nullptr);
    admit_script_lookup_types(raw.value(), nullptr);
    if (replay.setup.story) admit_story_lookup_types(raw.value(), story_candidates);
    raw.value().campaign_multiplayer = metadata.multiplayer;
    // A native map supplies scene facts without creating or validating lobby slots.
    skirmish::Fixture fixture; fixture.map = replay.setup.skirmish->map;
    auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog, raw.value());
    if (!inputs) return Result::failure(inputs.error());
    if (inputs.value().map_sha256 != replay.setup.skirmish->map_sha256)
        return fail<platform::PreparedCampaignBattle>("standalone replay map identity differs from the mounted map");
    // a battle that permitted debug commands carries the debug types; one recorded before that (or whose types could not
    // all be bound) is told apart by its content identity.
    const bool story = replay.setup.story.has_value();
    auto tables = native_scene_tables(raw.value(), metadata, inputs.value().placements, story, replay.setup.debug_permitted);
    if (tables && replay.setup.debug_permitted && units::content_identity(tables.value()) != replay.setup.content_identity)
        tables = native_scene_tables(raw.value(), metadata, inputs.value().placements, story);
    if (!tables) return Result::failure(tables.error());
    if (units::content_identity(tables.value()) != replay.setup.content_identity)
        return fail<platform::PreparedCampaignBattle>("standalone replay content identity differs from mounted campaign tables");
    inputs.value().tables = &tables.value();
    auto content = space_entry_content(replay.setup, inputs.value());
    if (!content) return Result::failure(content.error());
    if (replay.setup.campaign) {
        auto bound = bind_space_rules(replay.setup, inputs.value(), content.value());
        if (!bound) return Result::failure(bound.error());
    }
    ConflictRecord record; record.tactical = replay.setup;
    if (replay.setup.campaign) record.station = replay.setup.campaign->victory_station;
    auto start = space_entry_presentation_start(record, inputs.value());
    if (!start) return Result::failure(start.error());
    platform::PreparedCampaignBattle view; view.setup = replay.setup; view.tables = std::move(tables).value();
    view.start = std::move(start).value();
    view.content.sensors = std::move(content.value().sensors); view.content.durability = std::move(content.value().durability);
    view.content.motion = std::move(content.value().motion); view.content.combat = std::move(content.value().combat);
    view.content.abilities = std::move(content.value().abilities); view.content.fog = std::move(content.value().fog);
    view.content.map_box = content.value().map_box;
    view.victory = std::move(content.value().victory); view.economy = std::move(content.value().economy);
    return Result::success(std::move(view));
}

struct StockSpaceEntry::Impl {
    mutable std::once_flag prepared_once;
    mutable core::PreparedContentIdentity prepared_digest{};
    std::vector<core::ContentInputReceipt> prepared_models;
    struct MapContent {
        std::shared_ptr<const units::UnitTables> tables;
        skirmish::StartInputs inputs;
        std::optional<core::Diagnostic> refusal;
    };
    CampaignSetupPlan plan;
    units::GalacticTypeTable galactic;
    units::LoadInput replay_source;
    std::vector<SpaceEntryType> types;
    std::vector<SpaceEntrySide> sides;
    std::map<gc::PlayerId, std::string> active_names;
    gc::PlayerId active_owner(const tt::Player& player) const {
        return campaign_owner(player, active_names, [](auto) { return true; });
    }
    std::vector<SpaceEntryRelation> relations{};
    bool in_game_cinematics{}; // OA-02
    std::set<gc::PlayerId> missing_caps;
    StockNameSkips skips; // names that resolve to no loadable object (CGS-22), skipped; notes are skips.notes
    std::map<std::string, MapContent> maps;
    std::map<std::string, core::Diagnostic> type_refusals;
    std::map<gc::PlanetId, std::string> planet_maps;
    std::set<std::string> absent_planet_maps; // CGS-28: authored planet space maps the mounted view does not hold
    std::vector<gc::PlanetId> planets; // every planet of the plan, ascending (FindPlanet.Get_All_Planets in a battle)
    std::map<gc::PlanetId, bool> planet_destroyable_by_tsw; // WGT-100, per planet of the plan
    struct Station { std::string faction, type; gc::TypeId galactic{}; std::uint32_t level{}; };
    std::vector<Station> stations;
    // WGT-15: copied planet ability upgrade declarations, filtered at the live owner boundary.
    std::map<gc::PlanetId, std::vector<std::string>> global_upgrades;
    std::vector<std::string> nonfirst_upgrades;
    std::map<std::string, std::string, std::less<>> ai_xml;
    std::string campaign_difficulty; // the campaign's adjustment name (WGT-128), the room's agreed one in multiplayer
    tt::AiLevel campaign_level{tt::AiLevel::normal}; // that name as a level (#8171); set with the name
    std::shared_ptr<const script::foc::AiDifficultyTable> difficulty_table; // the mounted adjustments, as the lobby reads them
    std::map<std::string, script::foc::ai::PlayerType, std::less<>> ai_players;
    // WGT-124: the AI player type each player's galactic AI player has (its campaign assignment, WGA-02), when that type is
    // authored; a player missing here holds no AI player.
    std::map<gc::PlayerId, std::string> battle_ai_types;
    std::set<std::string> authored_ai_types; // upper-cased
    std::set<gc::PlayerId> ai_profiles; // players with an AI player type: an AI seat's, or the one the campaign assigns a human
    script::ScriptModules ai_modules;
    std::map<std::string, core::Diagnostic> ai_module_refusals;
    // WST-45: the object types a story battle's script names (its quoted names that are object types), by upper-cased plot
    // file: they join that battle's unit tables, as a script can create them.
    std::map<std::string, std::vector<std::string>> story_types;
    struct Briefing { gc::PlayerId player{}; SpaceBriefingContent attacker, defender; };
    std::vector<Briefing> briefings;
    // Presentation-only last-entry copy. Never part of a native checkpoint or hash.
    mutable std::mutex presentation_mutex;
    mutable std::optional<battle::BattleStart> presentation_start;
    // The closure the last entry resolved with and its identity, kept for the presentation step one tick later (#9742): deriving the
    // closure again from the staged record and hashing it again costs about a second each on the sim thread. The closure is a pure
    // function of the map and the record's roots, so a record with the same map and roots has this closure and this identity.
    struct ResolvedTables {
        std::string map;
        std::set<std::string> roots;
        bool story{}; // a mission plot's battle also takes the story lookups (WST-45), so it is part of the key
        bool debug{}; // a battle that permits debug commands also binds the debug creation types, so it is part of the key
        std::array<std::uint8_t, 32> identity{};
        units::UnitTables tables;
    };
    mutable std::shared_ptr<const ResolvedTables> resolved_tables;
    std::shared_ptr<const ResolvedTables> resolved_tables_for(const ConflictRecord& record, const units::UnitTables& raw) const {
        if (!record.tactical.skirmish) return {};
        std::shared_ptr<const ResolvedTables> held;
        { const std::lock_guard lock(presentation_mutex); held = resolved_tables; }
        if (!held || held->map != record.tactical.skirmish->map || held->roots != record_roots(raw, record, story_types)
            || held->story != !record.story_plot.empty() || held->debug != wants_debug_types(record)
            || held->identity != record.tactical.content_identity) return {}; // a record made with other tables derives its own
        return held;
    }
    // A battle binds the debug types when its agreed setup permits debug commands and, in a local game, the player has the
    // console switched on (CampaignSetupOptions::debug_spawn_types): the 948 extra types cost battle entry time and memory that a
    // game without a console has no use for. An online game follows the agreed flag alone, the same on every peer.
    [[nodiscard]] bool wants_debug_types(const ConflictRecord& record) const {
        // rc2 fallback: no extra debug types (the v0.3.13 binding); the strict admission waits for main.
        (void)record; return false;
    }
    StockTacticalReturnServices returning;
    explicit Impl(const CampaignSetupPlan& value) : plan(value) {}
    // the debug creation types of one raw table set (admit_debug_types), derived once when a battle first asks.
    mutable std::mutex debug_types_mutex;
    mutable std::map<const units::UnitTables*, std::vector<std::string>> debug_types_cache;
    mutable std::vector<core::LoadNote> debug_type_notes; // the types left out of the debug set, one note each (debug_types_mutex)
    [[nodiscard]] const std::vector<std::string>& debug_types(const units::UnitTables& raw) const {
        const std::lock_guard lock(debug_types_mutex);
        auto at = debug_types_cache.find(&raw);
        if (at == debug_types_cache.end()) at = debug_types_cache.emplace(&raw, admit_debug_types(raw, &debug_type_notes)).first;
        return at->second;
    }
    // The battle tables of a resolved record: with the debug types when the record permits debug commands and its content
    // identity says it was resolved with them (a record saved before they existed resolves without).
    [[nodiscard]] core::Result<units::UnitTables> record_tables(const units::UnitTables& raw, const ConflictRecord& record,
        const std::vector<battle::MapPlacement>& placements) const {
        if (!record.tactical.debug_permitted) return conflict_tables(raw, record, story_types, placements);
        const auto debug_first = wants_debug_types(record);
        if (debug_first) {
            auto debug = conflict_tables(raw, record, story_types, placements, {}, &debug_types(raw));
            if (debug && units::content_identity(debug.value()) == record.tactical.content_identity) return debug;
        }
        auto plain = conflict_tables(raw, record, story_types, placements);
        if (debug_first || !plain || units::content_identity(plain.value()) == record.tactical.content_identity) return plain;
        // A local game whose console switch changed since the battle began: the record keeps the tables it was made with.
        auto debug = conflict_tables(raw, record, story_types, placements, {}, &debug_types(raw));
        if (debug && units::content_identity(debug.value()) == record.tactical.content_identity) return debug;
        return plain;
    }
    const SpaceEntryType* type(gc::TypeId id) const {
        const auto at = std::find_if(types.begin(), types.end(), [id](const auto& row) { return row.galactic == id; });
        return at == types.end() ? nullptr : &*at;
    }
};
const core::PreparedContentIdentity& StockSpaceEntry::prepared_identity(const vfs::Vfs& filesystem) const {
    std::call_once(impl_->prepared_once, [&] {
        // These maps and tables remain outside the galaxy until a conflict opens. Commit their actual consumed
        // inputs now, rather than treating tick-zero galaxy equality as proof of future child-content equality.
        std::vector<std::uint8_t> prepared;
        const auto word = [&](std::uint64_t value) {
            for (unsigned i = 0; i < 8; ++i) prepared.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
        };
        const auto field = [&](std::string_view value) {
            word(value.size()); prepared.insert(prepared.end(), value.begin(), value.end());
        };
        field("eawr-gc-space-provider-v1");
        auto receipts = impl_->prepared_models;
        const auto receipt = [&](std::string_view path, std::string digest) {
            auto source = filesystem.stat(path);
            if (!source) throw std::runtime_error("prepared source is unavailable: " + std::string(path));
            receipts.push_back({source.value().canonical_path, source.value().layer_id, std::move(digest)});
        };
        const auto* pinned = impl_->maps.empty() ? nullptr : impl_->maps.begin()->second.tables.get();
        word(pinned != nullptr);
        if (pinned) {
            const auto tables_digest = units::content_identity(*pinned);
            prepared.insert(prepared.end(), tables_digest.begin(), tables_digest.end());
            word(pinned->inputs.size());
            for (const auto& input : pinned->inputs) {
                field(input.logical_path); field(input.sha256);
                if (!input.sha256.empty()) receipts.push_back({input.logical_path, input.layer_id, input.sha256});
            }
        }
        word(impl_->maps.size());
        for (const auto& [path, map] : impl_->maps) {
            field(path); field(map.inputs.map_sha256); field(map.refusal ? map.refusal->code : std::string_view{});
            receipt(path, map.inputs.map_sha256);
        }
        word(impl_->planet_maps.size());
        for (const auto& [planet, path] : impl_->planet_maps) { word(planet); field(path); }
        word(impl_->missing_caps.size()); for (const auto player : impl_->missing_caps) word(player);
        word(impl_->skips.names.size()); for (const auto& name : impl_->skips.names) field(name);
        word(impl_->type_refusals.size()); for (const auto& [name, refusal] : impl_->type_refusals) { field(name); field(refusal.code); }
        field(impl_->campaign_difficulty);
        const auto source = [&](const std::string& path, const std::string& contents) {
            const auto digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(contents.data()), contents.size()));
            field(path); field(digest); receipt(path, digest);
        };
        word(impl_->ai_xml.size());
        for (const auto& [path, contents] : impl_->ai_xml) source(path, contents);
        word(impl_->ai_modules.size());
        for (const auto& [path, script] : impl_->ai_modules) {
            const std::string& bytes = script.bytes();
            const auto program = script::program_digest(script);
            field(path); field(std::string_view(reinterpret_cast<const char*>(program.data()), program.size()));
            receipt(path, core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())));
        }
        word(impl_->ai_module_refusals.size());
        for (const auto& [path, refusal] : impl_->ai_module_refusals) { field(path); field(refusal.code); }
        const auto remembered = filesystem.remember_content_inputs(receipts);
        if (!remembered) throw std::runtime_error(remembered.error().message);
        impl_->prepared_digest.layers = prepared_content_layers(filesystem.layer_ids(), receipts);
        word(impl_->prepared_digest.layers.size());
        for (const auto& layer : impl_->prepared_digest.layers)
            prepared.insert(prepared.end(), layer.digest.begin(), layer.digest.end());
        impl_->prepared_digest.digest = core::sha256(prepared);
    });
    return impl_->prepared_digest;
}
void StockSpaceEntry::memory_inventory(diagnostics::GcMemory& m) const {
    m.row("shared.space_entry.metadata", impl_->galactic.types, impl_->types, impl_->sides, impl_->relations, impl_->ai_xml, impl_->ai_modules);
    for (const auto& [name, map] : impl_->maps) {
        static_cast<void>(name);
        if (!map.tables || !m.seen.insert(map.tables.get()).second) continue;
        const auto& t = *map.tables;
        m.row("shared.unit_tables.structures", t.units, t.projectiles, t.obstacles, t.priority_sets, t.categories, t.properties);
        for (const auto& u : t.units) {
            auto& bytes = m.rows["shared.unit_tables.collision"];
            if (!u.collision_meshes.capacity() || !m.seen.insert(u.collision_meshes.data()).second) continue;
            bytes += u.collision_meshes.capacity() * sizeof(units::CollisionMesh);
            for (const auto& mesh : u.collision_meshes) {
                bytes += m.bytes(mesh.name);
                if (!mesh.triangles.empty() && m.seen.insert(mesh.triangles.vertices().data()).second)
                    bytes += mesh.triangles.capacity_bytes();
            }
        }
    }
}

std::vector<core::LoadNote> StockSpaceEntry::load_notes() const {
    core::LoadNoteCollector collector;
    for (const auto& note : impl_->skips.notes) collector.append(note);
    { const std::lock_guard lock(impl_->debug_types_mutex); for (const auto& note : impl_->debug_type_notes) collector.append(note); }
    for (const auto& [path, map] : impl_->maps) {
        (void)path;
        for (const auto& note : map.inputs.placement_load_notes) collector.append(note);
    }
    return collector.snapshot();
}

StockSpaceEntry::StockSpaceEntry(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}

core::Result<void> space_entry_preparation_limit(const std::size_t maps, const std::size_t types) {
    if (maps > space_entry_max_maps)
        return fail<void>("the campaign names " + std::to_string(maps) + " space maps, more than the limit of "
            + std::to_string(space_entry_max_maps));
    if (types > gc::galactic_max_objects)
        return fail<void>("the campaign's space battles name " + std::to_string(types) + " object types, more than the limit of "
            + std::to_string(gc::galactic_max_objects));
    return core::Result<void>::success();
}

core::Result<std::shared_ptr<const StockSpaceEntry>> prepare_stock_space_entry(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& galactic, const CampaignSetupPlan& plan, const std::string_view difficulty,
    const PreparationAhead* ahead) {
    using Result = core::Result<std::shared_ptr<const StockSpaceEntry>>;
    const auto stopped = [ahead] { return ahead && ahead->stopped(); };
    const auto cancelled = [] { return fail<std::shared_ptr<const StockSpaceEntry>>("space entry preparation cancelled"); };
    auto impl = std::make_shared<StockSpaceEntry::Impl>(plan); impl->galactic = galactic;
    // Load trace: one name per part of this stretch, up to the map decodes (which have their own).
    std::optional<core::gc_load::Scope> part(std::in_place, "prep.space_entry.relations_and_return");
    auto relations = prepare_initial_campaign_relations(data, plan.player_bindings());
    if (!relations) return Result::failure(relations.error());
    for (std::size_t i = 0; i < relations.value().control.size(); ++i) {
        const auto& ally = relations.value().control[i];
        impl->relations.push_back({ally.player, ally.other, ally.allied, relations.value().placement[i].enemy});
    }
    auto returning = prepare_stock_tactical_return(filesystem, catalog, plan);
    if (!returning) return Result::failure(returning.error());
    impl->returning = std::move(returning).value();
    for (const auto& note : impl->returning.notes) impl->skips.notes.push_back(note);
    // OA-02: In_Game_Cinematics gates the attacker's opening arrival; the debug build leaves it off when the data omits it.
    const auto constants = data::load_document(filesystem, "Data/XML/GameConstants.xml");
    if (!constants) return Result::failure(constants.error());
    for (const auto& child : constants.value().root.children) {
        if (key(child.name) != key("In_Game_Cinematics")) continue;
        data::tag_trace::used(child);
        impl->in_game_cinematics = data::retail::boolean(child.raw_text).value_or(false);
    }
    part.emplace("prep.space_entry.galactic_types");
    std::set<std::string> load_types;
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = galactic.find(binding.original_type);
        if (!type) return fail<std::shared_ptr<const StockSpaceEntry>>("unbound galactic type");
        auto resolved_type = resolve_stock_name(catalog, type->name, data::Category::game_object, "galactic type", impl->skips);
        if (!resolved_type) return Result::failure(resolved_type.error());
        if (!resolved_type.value()) continue; // CGS-13/22: an unloadable type is left out of every table below
        const auto& object = *resolved_type.value();
        SpaceEntryType row;
        row.galactic = binding.id; row.tactical = type->name;
        row.population = units::population_in_space(type->population_value, type->space_override_population_value);
        row.space_allowed = type->can_participate_in_space.value_or(true);
        row.transport = behavior(*type, "TRANSPORT");
        row.squadron = behavior(*type, "DUMMY_SPACE_FIGHTER_SQUADRON") || behavior(*type, "SQUADRON");
        row.superweapon = std::any_of(type->category_mask.begin(), type->category_mask.end(), [](const auto& v) { return key(v) == "SUPER"; });
        row.unique_space_unit = type->unique_space_unit;
        row.named_hero = type->named_hero.value_or(false);
        row.generic_hero = key(type->object_class) == "GENERICHEROUNIT";
        row.attach_to_flagship = data::retail::boolean(text(object, "Attach_To_Flagship_During_Space_Battle")).value_or(false);
        row.orbital = behavior(*type, "DUMMY_ORBITAL_STRUCTURE");
        row.special_weapon = data::retail::boolean(text(object, "Is_Special_Weapon_In_Space")).value_or(false);
        row.additional_structure = text(object, "Tactical_Additional_Structure_Type");
        row.every_marker_type = text(object, "Place_Other_Type_At_Every_Specific_Marker_Position");
        row.base_position = text(object, "Base_Position");
        if (const auto hover = data::retail::leading_number(text(object, "Hover_Offset"))) row.hover_offset = hover->value;
        row.escorts = tokens(text(object, "Space_Escort_Unit_Types"));
        // WGP-188, WGCH-162/163: planet-held upgrades are a separate creation
        // family, including automatic corruption types and authored mission rewards.
        if (behavior(*type, "DUMMY_UPGRADE")) load_types.insert(type->name);
        // Load every eligible future ship, not just today's admitted roster. The resolver
        // must also work after production and on a fresh restored campaign.
        const bool spatial = behavior(*type, "DUMMY_STARSHIP") || row.transport || row.squadron
            || row.orbital || row.special_weapon || behavior(*type, "DUMMY_STAR_BASE");
        if (spatial || row.attach_to_flagship || row.named_hero || row.generic_hero || !type->unique_space_unit.empty()) load_types.insert(type->name);
        if (!type->unique_space_unit.empty()) load_types.insert(type->unique_space_unit);
        if (row.orbital && !row.every_marker_type.empty()) load_types.insert(row.every_marker_type);
        for (const auto& name : row.escorts) load_types.insert(name);
        if (behavior(*type, "DUMMY_STAR_BASE") && type->base_level && *type->base_level > 0)
            for (const auto& faction : type->affiliation) impl->stations.push_back({faction, type->name, binding.id, static_cast<std::uint32_t>(*type->base_level)});
        impl->types.push_back(std::move(row));
    }
    part.emplace("prep.space_entry.sides_and_briefings");
    for (const auto& player : plan.player_bindings()) {
        auto faction = catalog.resolve(player.faction, data::Category::faction);
        if (!faction) return Result::failure(faction.error());
        const auto cap_text = text(faction.value(), "Space_Tactical_Unit_Cap");
        const auto cap = data::retail::leading_number(cap_text);
        if (!cap || cap->value < Fixed{}) impl->missing_caps.insert(player.player.player_id);
        const bool human = std::any_of(plan.galaxy().seats.begin(), plan.galaxy().seats.end(), [&](const auto& seat) {
            return seat.active && seat.player == player.player.player_id && seat.kind == gc::SeatKind::human;
        });
        if (player.active) impl->active_names.emplace(player.player.player_id, player.faction);
        impl->sides.push_back({player.player.player_id, player.faction, cap ? cap->value : Fixed{}, human});
        StockSpaceEntry::Impl::Briefing briefing; briefing.player = player.player.player_id;
        std::vector<const data::Definition*> layers;
        for (const auto& name : faction.value().chain) layers.push_back(catalog.find(name, data::Category::faction));
        if (std::any_of(layers.begin(), layers.end(), [](const auto* p) { return !p; }))
            return fail<std::shared_ptr<const StockSpaceEntry>>("unbound briefing faction inheritance");
        for (const auto attacker : {true, false}) {
            auto& content = attacker ? briefing.attacker : briefing.defender;
            const std::string prefix = attacker ? "SpeechEvent_Tactical_Intro_Space_Attacker" : "SpeechEvent_Tactical_Intro_Space_Defender";
            content.fallback = text(faction.value(), prefix);
            content.command_bar_movie = text(faction.value(), "Tactical_Intro_Command_Bar_Movie_Name");
            for (const auto either : {true, false}) {
                auto& rows = either ? content.either : content.both;
                for (const auto* node : data::retail::list(layers, prefix + (either ? "_Conditional_Or" : "_Conditional_And"), data::retail::ListRule::append)) {
                    data::tag_trace::used(*node);
                    const auto fields = tokens(node->raw_text);
                    if (fields.size() != 4) return fail<std::shared_ptr<const StockSpaceEntry>>("invalid conditional briefing declaration");
                    const auto id = [&](const auto& name) { return key(name) == "NONE" ? std::uint64_t{} : battle::type_id(name); };
                    rows.push_back({id(fields[0]), id(fields[1]), id(fields[2]), fields[3]});
                }
            }
        }
        impl->briefings.push_back(std::move(briefing));
    }
    part.emplace("prep.space_entry.planets");
    std::set<std::string> maps, mission_maps;
    std::vector<std::string> mission_plots; // the space corruption missions' tactical plots (WST-45)
    std::vector<std::string> unnamed_missions; // mission map names that name no map path, in planet order
    std::map<std::string, std::string> map_planets; // planet space map path -> the planet types that name it
    for (const auto& location : plan.locations()) if (location.planet) {
        const auto* planet = data.planet(location.original_type);
        if (!planet) return fail<std::shared_ptr<const StockSpaceEntry>>("missing authored planet");
        impl->planet_destroyable_by_tsw.emplace(location.planet->id, planet->planet_is_destroyable_by_tsw.value_or(true));
        impl->planets.push_back(location.planet->id);
        auto path = map_path(planet->space_tactical_map);
        // Preserve a per-conflict refusal for generic maps without a selection producer; this must
        // not prevent an otherwise usable campaign's automatic/land paths from starting.
        auto located = resolve_stock_name(catalog, location.original_type, data::Category::game_object, "planet", impl->skips);
        if (!located) return Result::failure(located.error());
        if (!located.value()) continue; // CGS-13/22: a planet type that cannot be loaded gets no map and no upgrades here
        if (path) {
            impl->planet_maps.emplace(location.planet->id, path.value()); maps.insert(path.value());
            auto& named = map_planets[path.value()];
            named += (named.empty() ? "" : ", ") + location.original_type;
        }
        const auto& object = *located.value();
        // WGCH-126 / WGP-168 (#7357): a solo campaign also prepares the space corruption missions' own maps (each slot's
        // Tactical_Map_Name with Tactical_Game_Mode SPACE). Multiplayer takes the timed route (WGCH-08) and never plays them.
        if (plan.mode() != CampaignSetupMode::multiplayer) for (int slot = 1; slot <= 3; ++slot) {
            const auto prefix = "Corruption_" + std::to_string(slot) + "_Tactical_";
            if (key(text(object, prefix + "Game_Mode")) != "SPACE") continue;
            auto mission = map_path(text(object, prefix + "Map_Name"));
            if (mission) mission_maps.insert(std::move(mission).value());
            else unnamed_missions.push_back(mission.error().message);
            if (const auto script = text(object, prefix + "Script_Name"); !script.empty()) mission_plots.push_back(script);
        }
        if (const auto* abilities = object.value("Abilities")) {
            for (const auto& ability : abilities->value.children) if (key(ability.name) == "GALAXY_WIDE_UPGRADE_ABILITY") {
                bool global = true;
                std::string upgrade;
                for (const auto& child : ability.children) {
                    if (key(child.name) == "GALAXY_WIDE") { data::tag_trace::used(child); global = data::retail::boolean(child.raw_text).value_or(false); }
                    if (key(child.name) == "SPACE_UPGRADE_TYPE") { data::tag_trace::used(child); const auto names = tokens(child.raw_text); if (!names.empty()) upgrade = names.front(); }
                }
                if (global && !upgrade.empty()) { impl->global_upgrades[location.planet->id].push_back(upgrade); load_types.insert(upgrade); }
            }
        }
    }
    for (const auto& [planet, declarations] : impl->global_upgrades) {
        (void)planet;
        for (const auto& name : declarations) {
            auto upgrade = resolve_stock_name(catalog, name, data::Category::game_object, "Space_Upgrade_Type", impl->skips);
            if (!upgrade) return Result::failure(upgrade.error());
            if (!upgrade.value()) continue;
            if (!text(*upgrade.value(), "Previous_Upgrade_Level_Type").empty()) impl->nonfirst_upgrades.push_back(name);
        }
    }
    part.emplace("prep.space_entry.story_maps_and_types");
    // WST-50: a solo story campaign also prepares the maps of the space story battles its plots link to. WST-45: the object
    // types each story battle's script names (story battles and space corruption missions) load with the campaign.
    if (plan.mode() != CampaignSetupMode::multiplayer) {
        std::optional<core::gc_load::Scope> story_part(std::in_place, "prep.space_entry.story.plots");
        if (auto plots = load_story_plots(filesystem, data, plan)) {
            for (const auto& name : story_space_maps(plots.value().subplots)) {
                auto mission = map_path(name);
                if (mission) mission_maps.insert(std::move(mission).value());
                else unnamed_missions.push_back(mission.error().message);
            }
            story_part.emplace("prep.space_entry.story.missions");
            const auto missions = load_story_missions(filesystem, plots.value().subplots, mission_plots);
            story_part.emplace("prep.space_entry.story.scripts");
            auto named = story_script_types(filesystem, catalog, missions, load_types);
            impl->story_types = std::move(named.by_plot);
            story_part.reset();
            if (core::gc_load::trace.active())
                core::gc_load::trace.mark("prep.space_entry.story.scripts=" + std::to_string(named.scripts) + ".names:"
                    + std::to_string(named.names));
        }
    }
    part.emplace("prep.space_entry.type_probe");
    // CGS-13/22: one cut for the unit-table loader. A named type whose variant base is absent never reaches it (it would
    // be reported as a missing type and refuse the start); other resolve failures stay for the loader to report.
    for (auto at = load_types.begin(); at != load_types.end();) {
        auto probe = resolve_stock_name(catalog, *at, data::Category::game_object, "stock type name", impl->skips);
        if (probe && !probe.value()) at = load_types.erase(at); else ++at;
    }
    part.reset();
    if (core::gc_load::trace.active())
        core::gc_load::trace.mark("prep.space_entry.early.types=" + std::to_string(plan.type_bindings().size())
            + ".loaded_names:" + std::to_string(load_types.size()) + ".maps:" + std::to_string(maps.size()));
    // CGS-28: retail opens a planet's map only when its battle starts, so an absent one never refuses the campaign. It is
    // left out with one load note, and that planet's space battle cannot be fought (availability).
    for (const auto& [path, planets] : map_planets) {
        const auto found = filesystem.stat(path);
        if (found || found.error().code != vfs::diagnostic_codes::not_found) continue;
        maps.erase(path);
        impl->absent_planet_maps.insert(path);
        core::LoadNote note;
        note.code = "campaign_planet_map_missing";
        note.message = "Space_Tactical_Map " + path + " of planet " + planets
            + " is not in the game files: space battles there are resolved automatically";
        note.effective_value = "auto-resolve";
        impl->skips.notes.push_back(std::move(note));
    }
    if (const auto within = space_entry_preparation_limit(maps.size(), load_types.size()); !within)
        return Result::failure(within.error());
    std::set<std::string> obstacles;
    const auto object_types = assets::object_type_catalog(catalog);
    // The placed objects of one space map the unit tables load as obstacles: no marker, unless it serves an automatic
    // ability (BHR-10).
    const auto placed_objects = [&](const core::Result<MapPlacedTypes>& decoded) -> core::Result<std::set<std::string>> {
        using Placed = core::Result<std::set<std::string>>;
        if (!decoded) return Placed::failure(decoded.error());
        if (decoded.value().kind != assets::MapKind::space) return fail<std::set<std::string>>("authored space map has the wrong layer");
        std::set<std::string> names;
        for (const auto& name : decoded.value().names) {
            auto placed = resolve_stock_name(catalog, name, data::Category::game_object, "map placement", impl->skips);
            if (!placed) return Placed::failure(placed.error());
            if (!placed.value()) continue;
            const auto& object = *placed.value();
            // WGT-121: each candidate is a live unit root, including those only reachable through a map.
            const auto spawns = skirmish::map_load_spawns(object);
            if (!spawns.empty()) {
                for (const auto& choice : spawns) {
                    auto target = resolve_stock_name(catalog, choice.type, data::Category::game_object, "Map_Load_Spawn_Table", impl->skips);
                    if (!target) return Placed::failure(target.error());
                    if (target.value()) load_types.insert(target.value()->object_id);
                }
                continue;
            }
            const auto is_marker = data::retail::boolean(text(object, "Is_Marker")).value_or(false);
            const auto behavior_names = tokens(text(object, "Behavior"));
            if ((key(object.type_name) == "MARKER" || is_marker
                || std::any_of(behavior_names.begin(), behavior_names.end(), [](const auto& word) { return key(word) == "MARKER"; }))
                && !units::authors_automatic_ability(object, sim::tactical::BattleDomain::space)) continue;
            names.insert(name);
        }
        return Placed::success(std::move(names));
    };
    // The maps decode side by side; their types are looked up here, map after map, so notes and refusals keep the path order.
    std::map<std::string, core::Result<MapPlacedTypes>> decoded_maps;
    {
        core::gc_load::Scope decodes("prep.space_entry.map_decodes");
        std::set<std::string> wanted = maps;
        wanted.insert(mission_maps.begin(), mission_maps.end());
        const std::vector<std::string> paths(wanted.begin(), wanted.end());
        const auto threads = std::clamp(std::thread::hardware_concurrency() / 2U, 1U, 4U);
        auto decoded = map_placed_types(filesystem, paths, object_types, threads, ahead);
        for (std::size_t i = 0; i < paths.size(); ++i) decoded_maps.emplace(paths[i], std::move(decoded[i]));
    }
    if (stopped()) return cancelled();
    for (const auto& path : maps) {
        auto placed = placed_objects(decoded_maps.at(path));
        if (!placed) return Result::failure(placed.error());
        obstacles.insert(placed.value().begin(), placed.value().end());
    }
    // A mission map that cannot be prepared, or does not fit under the map cap, never refuses the campaign: it is left
    // out with a load note, and that mission takes the direct route (WGCH-199).
    const auto skip_mission_map = [&](const std::string& path, const std::string& reason) {
        core::LoadNote note;
        note.code = "campaign_corruption_mission_map_skipped";
        note.message = "space corruption mission map " + path + " is left out: " + reason;
        note.effective_value = "mission refused";
        impl->skips.notes.push_back(std::move(note));
    };
    for (const auto& reason : unnamed_missions) skip_mission_map("(unnamed)", reason);
    for (auto at = mission_maps.begin(); at != mission_maps.end();) {
        if (maps.contains(*at)) { at = mission_maps.erase(at); continue; }
        if (maps.size() >= space_entry_max_maps) {
            skip_mission_map(*at, "the campaign's limit of " + std::to_string(space_entry_max_maps) + " space maps is reached");
            at = mission_maps.erase(at);
            continue;
        }
        auto placed = placed_objects(decoded_maps.at(*at));
        if (!placed) { skip_mission_map(*at, placed.error().message); at = mission_maps.erase(at); continue; }
        obstacles.insert(placed.value().begin(), placed.value().end());
        maps.insert(*at);
        ++at;
    }
    if (stopped()) return cancelled();
    const auto private_store = ahead ? scene::VfsAssetCache::make_private_store() : scene::VfsAssetCache::StoreHandle{};
    scene::VfsAssetCache cache(filesystem, private_store);
    units::LoadInput load; load.campaign_scene = true; load.catalog = &catalog; load.filesystem = &filesystem;
    const auto scanned = script_lookup_scan(filesystem, load);
    if (scanned) load.scanned_script_names = &*scanned;
    // A mod may write one type in two cases (a reference tag against its declaration): the load and every battle's native
    // scene name it once.
    load.types = campaign_type_names({load_types.begin(), load_types.end()}, &catalog, &impl->skips.notes);
    load.obstacles = campaign_type_names({obstacles.begin(), obstacles.end()}, &catalog, &impl->skips.notes);
    // WST-45: a solo campaign's story battles also look up every declared space-creatable type.
    std::vector<std::string> story_candidates, story_loads;
    if (plan.mode() != CampaignSetupMode::multiplayer) {
        core::gc_load::Scope candidates_scope("prep.space_entry.story_lookup_candidates");
        story_candidates = story_lookup_candidates(catalog);
        story_loads = unplaced_story_lookups(story_candidates, load.obstacles);
        load.story_lookup_names = &story_loads;
    }
    impl->replay_source.types = load.types; impl->replay_source.obstacles = load.obstacles;
    const bool trace_model_paths = core::gc_load::trace.active();
    const auto model_loads_before = trace_model_paths ? cache.model_stats().unique_loads : 0;
    std::set<std::string> requested_model_paths, failed_model_paths, late_model_hints, reader_model_paths;
    std::mutex reader_model_paths_mutex;
    // Detail only: one recording per model reader thread (declared before the prefetch so the readers are joined first).
    const bool split_profile = trace_model_paths && core::gc_load::detail.load(std::memory_order_relaxed);
    core::load_profile::Recording consumer_profile;
    std::mutex reader_profiles_mutex;
    std::vector<std::unique_ptr<core::load_profile::Recording>> reader_profiles;
    // Loader::Frames needs table inputs for its full lifetime, but render payloads need only survive in the same
    // bounded suffix retained after preparation today. Aliased references retain the original full-sharing policy.
    // Keep the scope around the table load only: projections and any full pins are gone before map/AI preparation.
    std::optional<units::SharedModelPreparation> preparation_models;
    try {
        preparation_models.emplace(filesystem, catalog, scene::default_model_cache_budget_bytes, private_store);
    } catch (const std::logic_error& refusal) {
        if (trace_model_paths) core::gc_load::trace.mark("unit_model_lifetime.refused=" + std::string(refusal.what()));
        return fail<std::shared_ptr<const StockSpaceEntry>>("model preparation refused: " + std::string(refusal.what()));
    }
    if (!preparation_models->stats().bounded) {
        core::LoadNote note;
        note.code = "campaign_model_cache_fallback";
        note.message = "model preparation uses legacy full retention: " + preparation_models->stats().fallback_reason;
        note.effective_value = "legacy full retention";
        impl->skips.notes.push_back(std::move(note));
    }
    // Model facts store (G1): a model the store knows is answered from its record (bones, collision meshes) and is neither
    // read, hashed nor decoded; any other model goes through the preparation exactly as before and is recorded for the next
    // Start. A multiplayer content contract never reads or writes the store: those models are decoded from verified bytes.
    // The model file hashes (the same store, kind 3) follow the same rule.
    if (plan.mode() == CampaignSetupMode::multiplayer) preparation_models->set_file_hash_cache_enabled(false);
    platform::ModelFactsScope facts(filesystem, [&](const std::string_view path) { return preparation_models->model(path); },
        plan.mode() != CampaignSetupMode::multiplayer);
    const auto facts_lookup = facts.lookup();
    // Preserve BASE's empty model input digests; projections do not change the prepared input report.
    load.model = [&](const std::string_view path) {
        if (stopped()) return static_cast<const assets::Model*>(nullptr); // unrecorded: the whole result is dropped
        if (trace_model_paths) requested_model_paths.emplace(path);
        const auto* model = facts_lookup(path);
        if (trace_model_paths && model == nullptr) failed_model_paths.emplace(path);
        return model;
    };
    if (plan.mode() == CampaignSetupMode::multiplayer) load.digest = [&](std::string_view path) {
        const auto source = filesystem.stat(path);
        if (!source) throw std::runtime_error("prepared model source is unavailable: " + std::string(path));
        impl->prepared_models.push_back({source.value().canonical_path, source.value().layer_id, preparation_models->sha256(path)});
        // This extra commitment belongs to the prepared owner; keep the legacy table/replay input digest empty.
        return std::string{};
    };
    // Decode independent model files ahead of the ordered unit-table consumer. The store admits
    // results only on the consumer's request, preserving its diagnostics and cache order.
    scene::ModelPrefetchOptions model_options;
    model_options.fixed_readers = 2;
    model_options.window_bytes = 256ULL << 20U;
    model_options.store = private_store;
    if (trace_model_paths) model_options.decode_hook = [&](const std::string_view path) {
        {
            std::lock_guard lock(reader_model_paths_mutex);
            reader_model_paths.emplace(path);
        }
        // Reader recordings assume ModelPrefetch owns its reader threads and joins them before `reader_profiles` is destroyed
        // (a shared pool would leave the thread_local `active` pointing at a destroyed recording).
        if (split_profile && core::load_profile::active == nullptr) {
            std::lock_guard lock(reader_profiles_mutex);
            reader_profiles.push_back(std::make_unique<core::load_profile::Recording>());
            core::load_profile::active = reader_profiles.back().get();
        }
    };
    scene::ModelPrefetch model_prefetch(filesystem, model_options);
    // A model with a facts record is not offered to the readers (they would read and decode it for nothing).
    facts.wire_hints(load,
        [&](const std::string& path) {
            if (stopped()) return;
            if (trace_model_paths && requested_model_paths.contains(path)) late_model_hints.insert(path);
            preparation_models->hint(model_prefetch, path);
        },
        [&](const std::string& path) { model_prefetch.taken(path); },
        [&](const std::string& path) { model_prefetch.skipped(path); });
    std::optional<core::gc_load::Scope> unit_tables(std::in_place, "prep.space_entry.unit_tables_and_models");
    // Restores the load thread's recording even if the load throws: `consumer_profile` lives on this stack frame.
    struct RecordingGuard final {
        core::load_profile::Recording* prior;
        ~RecordingGuard() { core::load_profile::active = prior; }
    };
    auto tables = [&] {
        const RecordingGuard guard{core::load_profile::active};
        if (split_profile) core::load_profile::active = &consumer_profile;
        return units::load_unit_tables(load);
    }();
    model_prefetch.finish();
    if (stopped()) return cancelled();
    {
        // Records of the models this Start decoded are written now (load time, never during gameplay).
        core::gc_load::Scope facts_flush("prep.space_entry.unit_tables_and_models.facts_flush");
        facts.finish();
    }
    const auto lifetime_stats = preparation_models->stats();
    preparation_models.reset();
    unit_tables.reset();
    if (split_profile) {
        const std::string prefix = "prep.space_entry.unit_tables_and_models";
        mark_unit_table_profile(consumer_profile, prefix + ".load");
        core::load_profile::Recording readers;
        for (const auto& recording : reader_profiles) core::load_profile::merge(readers, *recording);
        mark_unit_table_profile(readers, prefix + ".readers");
        const auto ahead = model_prefetch.stats();
        core::gc_load::trace.mark(prefix + ".prefetch.planned=" + std::to_string(ahead.planned) + ".decoded=" + std::to_string(ahead.decoded)
            + ".served_ready=" + std::to_string(ahead.served_ready) + ".served_inflight=" + std::to_string(ahead.served_inflight)
            + ".served_unstarted=" + std::to_string(ahead.served_unstarted) + ".unplanned=" + std::to_string(ahead.unplanned)
            + ".unrequested=" + std::to_string(ahead.unrequested) + ".skipped=" + std::to_string(ahead.skipped)
            + ".reader_threads=" + std::to_string(reader_profiles.size()));
    }
    if (core::gc_load::trace.active()) {
        const auto facts_stats = facts.stats();
        core::gc_load::trace.mark("unit_model_facts.active=" + std::to_string(facts.active())
            + ".requests=" + std::to_string(facts_stats.requests) + ".hits=" + std::to_string(facts_stats.hits)
            + ".misses=" + std::to_string(facts_stats.misses) + ".puts=" + std::to_string(facts_stats.puts)
            + ".puts_skipped=" + std::to_string(facts_stats.puts_skipped) + ".unresolved=" + std::to_string(facts_stats.unresolved)
            + ".records_invalid=" + std::to_string(facts_stats.records_invalid) + ".stamp_changed=" + std::to_string(facts_stats.stamp_changed)
            + ".not_loadable=" + std::to_string(facts_stats.not_loadable)
            + ".resolve_ms=" + std::to_string(facts_stats.resolve_ns / 1000000) + ".lookup_ms=" + std::to_string(facts_stats.lookup_ns / 1000000));
        const auto stats = model_prefetch.stats();
        core::gc_load::trace.mark("unit_model_parallel.peak_estimated_bytes=" + std::to_string(stats.held_bytes_peak)
            + ".readers_peak=" + std::to_string(stats.readers_peak));
        core::gc_load::trace.mark("unit_model_lifetime.bounded=" + std::to_string(lifetime_stats.bounded)
            + ".reference_aliases=" + std::to_string(lifetime_stats.reference_aliases)
            + ".populated_store=" + std::to_string(lifetime_stats.populated_store)
            + ".protected_initial_bytes=" + std::to_string(lifetime_stats.protected_initial_bytes)
            + ".requests=" + std::to_string(lifetime_stats.requests)
            + ".aliases=" + std::to_string(lifetime_stats.aliases)
            + ".decodes=" + std::to_string(cache.model_stats().unique_loads - model_loads_before)
            + ".projection_bytes=" + std::to_string(lifetime_stats.projection_bytes)
            + ".fallback_reason=" + lifetime_stats.fallback_reason);
        // Readers are joined: classify speculative-only paths separately from a hint arriving after consumption.
        // Alongside the actual shared-store decode counter this identifies surplus work without changing admission.
        for (const auto& path : reader_model_paths) {
            if (!requested_model_paths.contains(path)) core::gc_load::trace.mark("unit_model_unused_reader=" + path);
            if (late_model_hints.contains(path)) core::gc_load::trace.mark("unit_model_late_reader=" + path);
            if (failed_model_paths.contains(path)) core::gc_load::trace.mark("unit_model_failed_reader=" + path);
        }
    }
    if (!tables) return Result::failure(tables.error());
    tables.value().campaign_multiplayer = plan.rules_flavour() == CampaignRulesFlavour::multiplayer;
    mark_script_lookup_types(tables.value(), scanned);
    admit_destruction_survivor_types(tables.value(), &impl->skips.notes);
    admit_script_lookup_types(tables.value(), &impl->skips.notes);
    // Raw campaign metadata is frozen once. Only each battle's reachable subset
    // is converted to validated tactical content; unrelated prototypes are not inputs.
    const auto raw = std::make_shared<units::UnitTables>(std::move(tables).value());
    const std::shared_ptr<const units::UnitTables> pinned = raw;
    // The story lookup check and the data identity read the frozen tables and the mounted files only, so they run beside
    // the rest of this function. Nothing below reads `story_named` (only a story battle's own tables do): it is filled in
    // at the end, before the result is handed out. The identity is taken, and refuses, at its original point in the map
    // loop. A tag-traced load keeps the serial order. Without a free thread each runs where its result is taken.
    const bool beside = !data::tag_trace::enabled();
    std::future<std::vector<std::string>> story_work;
    if (!story_candidates.empty()) {
        if (beside) story_work = core::run_beside([&story_candidates, tables = pinned.get()] {
            return bound_story_lookup_types(*tables, story_candidates);
        });
        else admit_story_lookup_types(*raw, story_candidates);
    }
    const auto read_identity = [&filesystem] {
        core::gc_load::Scope identity_scope("prep.space_entry.data_identity");
        return skirmish::read_data_identity(filesystem);
    };
    std::future<core::Result<skirmish::DataIdentity>> identity_work;
    if (beside && !maps.empty()) identity_work = core::run_beside(read_identity);
    const bool measure_reachable = core::gc_load::trace.active();
    const Reachability diagnostics(*pinned);
    const auto reachable_origin = core::gc_load::Clock::now();
    core::gc_load::Clock::duration reachable_time{};
    std::size_t reachable_calls{};
    const auto diagnose = [&](std::set<std::string> roots, const std::vector<battle::MapPlacement>& placements) {
        const auto start = measure_reachable ? core::gc_load::Clock::now() : core::gc_load::Clock::time_point{};
        auto result = reachable_tables(diagnostics, std::move(roots), placements, true, Closure::diagnostics);
        if (measure_reachable) {
            reachable_time += core::gc_load::Clock::now() - start;
            ++reachable_calls;
        }
        return result;
    };
    // Cache independent reachable capability diagnostics once, without building
    // combat content or allowing unrelated types to poison another battle.
    for (const auto& type : pinned->units) {
        const auto diagnostic = diagnose({key(type.id)}, {});
        if (!diagnostic) impl->type_refusals.emplace(key(type.id), diagnostic.error());
    }
    script::foc::AiSetup ai;
    if (auto prepared = skirmish::enable_goal_system(filesystem, ai); !prepared) return Result::failure(prepared.error());
    auto modules = skirmish::ai_modules(filesystem, ai, true);
    if (!modules) return Result::failure(modules.error());
    impl->ai_xml = std::move(ai.xml);
    impl->ai_modules = std::move(modules).value();
    if (const auto* campaign = data.campaign(plan.campaign_name())) {
        std::vector<std::string> paths;
        for (const auto& [path, xml] : impl->ai_xml) {
            (void)xml;
            if (key(path).starts_with("DATA/XML/AI/PLAYERS/")) paths.push_back(path);
        }
        auto authored = script::foc::ai::load_ai_data_files(impl->ai_xml,
            [](auto, auto) { return std::optional<script::foc::ai::Real>{}; }, paths);
        if (!authored) return Result::failure(authored.error());
        for (const auto& [name, type] : authored.value().players) impl->authored_ai_types.insert(name);
        for (const auto& binding : plan.player_bindings()) {
            const auto id = binding.player.player_id;
            const auto assigned = campaign_assigned_ai_type(*campaign, binding.faction);
            if (binding.active && !assigned.empty() && impl->authored_ai_types.contains(script::foc::ai::upper_case(assigned)))
                impl->ai_profiles.insert(id);
            const auto choice = ai_controller_choice(data, *campaign, plan.rules_flavour(), binding.faction);
            if (!choice.missing.empty() || choice.type.empty()) continue;
            const auto type = authored.value().players.find(script::foc::ai::upper_case(choice.type));
            if (type == authored.value().players.end()) continue;
            impl->battle_ai_types.emplace(id, type->first);
            const auto& seats = plan.galaxy().seats;
            if (binding.active && std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
                    return seat.active && seat.player == id && seat.kind == gc::SeatKind::ai; })) impl->ai_profiles.insert(id);
        }
    }
    if (!difficulty.empty()) {
        // D10: freeze authored mappings, but resolve only actual AI participants.
        // A human or inactive faction need not declare a tactical AI player type.
        std::vector<std::string> paths;
        for (const auto& [path, xml] : impl->ai_xml) {
            (void)xml;
            if (key(path).starts_with("DATA/XML/AI/PLAYERS/")) paths.push_back(path);
        }
        auto players = script::foc::ai::load_ai_data_files(impl->ai_xml,
            [](auto, auto) { return std::optional<script::foc::ai::Real>{}; }, paths);
        if (!players) return Result::failure(players.error());
        impl->ai_players = std::move(players.value().players);
        impl->campaign_difficulty = key(difficulty);
        // #8171: the agreed name becomes a level once, here, from the same frozen inputs on every peer. It is never required
        // to equal an entry name of any AI player type.
        impl->difficulty_table = skirmish::load_difficulty_table(filesystem);
        const auto* table = impl->difficulty_table.get();
        std::vector<MpLevelEntries> all_types;
        for (const auto& [name, type] : impl->ai_players) { (void)type; all_types.push_back(mp_type_entries(table, name)); }
        const LobbyAiLevels type_levels = [table](const std::string_view name) { return mp_type_entries(table, name); };
        const auto agreed = agreed_mp_level(difficulty, campaign_difficulty_entries(data, plan.campaign_name(), type_levels),
            all_types);
        impl->campaign_level = agreed.level;
        core::LoadNote note;
        note.code = "campaign_mp_ai_difficulty_level";
        note.message = "campaign AI difficulty '" + std::string(difficulty) + "' runs at level "
            + std::string(tt::to_string(agreed.level)) + (agreed.assumed ? " (the name matches no authored entry: Normal assumed)" : "")
            + "; each AI slot uses its own player type's entry for that level";
        note.effective_value = std::string(tt::to_string(agreed.level));
        if (agreed.assumed) impl->skips.notes.push_back(std::move(note));
    }
    // SOS-01/40/45: freeze candidate attachment bytes along with the campaign
    // tables. Each child selects only its reachable types below, including
    // companions, reserves and types created after entry. Keep failures per
    // module so an unrelated missing script cannot refuse every battle.
    for (const auto& unit : pinned->units) {
        script::foc::AiType type;
        type.lua_script = unit.lua_script;
        ai.content.types.push_back(std::move(type));
    }
    for (const auto& path : script::foc::required_modules(ai)) {
        if (impl->ai_modules.contains(path) || impl->ai_module_refusals.contains(path)) continue;
        auto script = script::read_script(filesystem, path);
        if (!script) { impl->ai_module_refusals.emplace(path, script.error()); continue; }
        impl->ai_modules.emplace(path, std::move(script).value());
    }
    std::optional<skirmish::DataIdentity> data_identity;
    skirmish::CampaignStartInputsCache start_inputs_cache;
    start_inputs_cache.object_types = &object_types;
    for (const auto& path : maps) {
        if (stopped()) return cancelled();
        // Hash the immutable mounted closure at the first original identity-read
        // point, preserving refusal order and avoiding work for an empty map set.
        if (!data_identity) {
            auto identity = identity_work.valid() ? identity_work.get() : read_identity();
            if (!identity) return Result::failure(identity.error());
            data_identity = std::move(identity).value();
        }
        // Campaign maps have campaign markers and need not satisfy skirmish lobby
        // capacity/team eligibility. Decode the actual map, then read its scene facts.
        skirmish::Fixture fixture; fixture.map = path;
        for (const auto& side : impl->sides) fixture.slots.push_back({side.player, side.faction, 0, side.human, {}});
        std::optional<core::gc_load::Scope> start_inputs(std::in_place, "prep.space_entry.map_start_inputs");
        auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog, *pinned, *data_identity, start_inputs_cache);
        start_inputs.reset();
        if (!inputs && mission_maps.contains(path)) { skip_mission_map(path, inputs.error().message); continue; }
        if (!inputs) return Result::failure(inputs.error());
        const auto diagnostic = diagnose({}, inputs.value().placements);
        impl->maps.emplace(path, StockSpaceEntry::Impl::MapContent{pinned, std::move(inputs).value(),
            diagnostic ? std::optional<core::Diagnostic>{} : diagnostic.error()});
    }
    if (measure_reachable) {
        // Aggregate elapsed validation spans, excluding the interleaved map/module IO.
        core::gc_load::trace.span("prep.space_entry.reachable_tables.total", reachable_origin, reachable_origin + reachable_time);
        core::gc_load::trace.mark("prep.space_entry.reachable_tables.calls=" + std::to_string(reachable_calls));
    }
    if (story_work.valid()) raw->story_named = story_work.get();

    return Result::success(std::shared_ptr<const StockSpaceEntry>(new StockSpaceEntry(std::move(impl))));
}

bool StockSpaceEntry::available(const ConflictRecord& record) const noexcept {
    return availability(record).has_value();
}
core::Result<void> StockSpaceEntry::availability(const ConflictRecord& record) const {
    if (!impl_ || record.layer != BattleLayer::space) return fail<void>("conflict is not a prepared space battle");
    if (impl_->missing_caps.contains(record.invader) || impl_->missing_caps.contains(record.defender))
        return fail<void>("missing or invalid participating faction tactical cap");
    auto path = map_path(record.map_identity);
    if (!path) return core::Result<void>::failure(path.error());
    const auto at = impl_->maps.find(path.value());
    if (at == impl_->maps.end() && impl_->absent_planet_maps.contains(path.value())) {
        core::Diagnostic absent;
        absent.code = std::string(vfs::diagnostic_codes::not_found);
        absent.message = "the planet's tactical map " + path.value() + " is not in the game files";
        absent.logical_path = path.value();
        return core::Result<void>::failure(std::move(absent));
    }
    if (at == impl_->maps.end()) return fail<void>("selected planet map was not prepared");
    if (at->second.refusal) return core::Result<void>::failure(*at->second.refusal);
    for (const auto& force : record.forces) {
        const auto* type = impl_->type(force.type);
        if (!type) return fail<void>("missing current fleet type binding");
        if (!type->space_allowed || type->transport || type->attach_to_flagship) continue;
        const auto name = type->unique_space_unit.empty() ? type->tactical : type->unique_space_unit;
        const auto refusal = impl_->type_refusals.find(key(name));
        if (refusal != impl_->type_refusals.end()) return core::Result<void>::failure(refusal->second);
    }
    return core::Result<void>::success(); // WGT-52..54: missing markers skip objects during preparation.
}
bool StockSpaceEntry::map_absent(const ConflictRecord& record) const {
    // A mission or story battle names its own map and keeps its own route.
    if (!impl_ || record.layer != BattleLayer::space || record.corruption_mission || !record.story_plot.empty()) return false;
    const auto path = map_path(record.map_identity);
    return path && impl_->absent_planet_maps.contains(path.value());
}
tt::StoryDifficulty campaign_battle_scales(const script::foc::AiDifficultyAdjustment& adjustment) {
    const auto bounded = [](const script::numeric::LuaNumber value, const std::int64_t lower, const std::int64_t upper) {
        const auto converted = script::numeric::to_fixed(value);
        const auto raw = converted ? converted.value().raw() : (value < script::numeric::LuaNumber{0} ? lower : upper);
        return Fixed::from_raw(std::clamp(raw, lower, upper));
    };
    constexpr auto combat = tt::max_damage_multiplier * Fixed::scale;
    constexpr auto economy = tt::StoryDifficulty::economy_limit;
    return {bounded(adjustment.health, 1, combat), bounded(adjustment.shield, 0, combat),
        bounded(adjustment.damage, 0, combat), bounded(adjustment.credit, 0, economy),
        bounded(adjustment.space_build_time, 1, economy)};
}

std::optional<script::foc::AiDifficultyAdjustment> campaign_battle_adjustment(
    const script::foc::AiDifficultyTable& table, tt::PlayerId player, tt::AiLevel level,
    const GameSession::BattleAiTypes& initial, const GameSession::BattleAiTypes& switched) {
    if (const auto type = switched.find(player); type != switched.end()) {
        if (key(type->second) == "HUMAN") return script::foc::AiDifficultyAdjustment{};
        return table.resolve(type->second, level);
    }
    if (const auto type = initial.find(player); type != initial.end()) return table.resolve(type->second, level);
    return std::nullopt;
}

namespace {
tt::DifficultyScale space_difficulty_scale(tt::PlayerId player, const script::foc::AiDifficultyAdjustment& adjustment) {
    const auto scales = campaign_battle_scales(adjustment);
    return {player, scales.hull, scales.shields, scales.damage};
}
std::vector<const gc::Fleet*> ordered_space_fleets(const ConflictRecord& record, const gc::GalacticSnapshot& snapshot) {
    std::vector<const gc::Fleet*> fleets;
    for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == record.planet
        && (fleet.owner == record.invader || fleet.owner == record.defender)) fleets.push_back(&fleet);
    std::stable_sort(fleets.begin(), fleets.end(), [](const auto* a, const auto* b) {
        return std::pair(a->motion.orbit_entry, a->id) < std::pair(b->motion.orbit_entry, b->id);
    });
    return fleets;
}
} // namespace

bool populate_space_solver_side(const ConflictRecord& record, const SpaceEntryInputs& input, const SpaceEntrySide& owner,
    const PendingRetreatRules* retreat, const std::span<const std::string> station_levels,
    const script::foc::AiDifficultyAdjustment* adjustment, AutoResolveBattleSide& side, std::vector<std::string>& notes) {
    side.capacity = std::max(Fixed{}, owner.cap);
    const auto deployed = select_initial_force_ids(record, input, owner, notes);
    if (!deployed) {
        notes.insert(notes.begin(), deployed.error().message);
        return false;
    }
    // WR-45/47: a prompt forfeit alone cannot withdraw a side. Only roster members escape.
    std::vector<sim::EntityId> leaving;
    if (retreat) {
        // WGM-213: the original's auto-resolve withdraws whatever the tactical retreat gate says, so an owned superweapon (WR-43),
        // which only keeps its owner in a fought battle, holds nobody back here.
        auto rules = *retreat;
        for (auto& row : rules.sides) row.owns_superweapon = false;
        (void)pending_retreat_gate(rules, side.owner, &leaving);
        for (const auto& row : retreat->sides) if (row.player == side.owner) side.countdown = row.countdown_seconds;
    }
    side.can_retreat = false;
    for (auto& entry : side.roster) {
        entry.can_leave = !entry.unit.planet && std::find(leaving.begin(), leaving.end(), entry.unit.id) != leaving.end();
        side.can_retreat |= entry.can_leave;
        if (entry.unit.planet) {
            entry.population = Fixed{};
            if (station_levels.empty()) {
                notes.insert(notes.begin(), "missing station level");
                return false;
            }
            entry.station_levels.assign(station_levels.begin(), station_levels.end());
            continue;
        }
        const auto force = std::find_if(record.forces.begin(), record.forces.end(),
            [&](const auto& row) { return row.id == entry.unit.id; });
        if (force == record.forces.end()) { notes.insert(notes.begin(), "missing live space force"); return false; }
        const auto type = std::find_if(input.types.begin(), input.types.end(), [&](const auto& row) { return row.galactic == force->type; });
        // WGT-19: transports have a separate admission count and register no population.
        if (type == input.types.end()) {
            notes.insert(notes.begin(), "unknown space force type " + entry.unit.type);
            return false;
        }
        entry.population = type->transport || entry.unit.transport ? Fixed{} : std::max(Fixed{}, type->population);
        entry.waiting = std::find(deployed.value().begin(), deployed.value().end(), force->id) == deployed.value().end();
    }
    if (adjustment && side.computer) {
        const auto scale = space_difficulty_scale(side.owner, *adjustment);
        side.difficulty = {scale.health, scale.shield, scale.damage};
    }
    return true;
}

// WGT-128, #8171: MP leaves non-playable and neutral slots at their default level.
std::optional<script::foc::AiDifficultyAdjustment> StockSpaceEntry::solver_adjustment(const AutoResolveBattleContext& battle,
    const AutoResolveBattleSide& side, const std::string& faction, const std::string& map_name,
    const GameSession::BattleAiTypes& switched) const {
    if (!battle.difficulty_enabled || !side.computer || !impl_->difficulty_table || impl_->campaign_difficulty.empty()) return {};
    auto level = impl_->campaign_level;
    if (impl_->plan.rules_flavour() == CampaignRulesFlavour::multiplayer) {
        level = tt::AiLevel::normal;
        const auto path = map_path(map_name);
        if (path) if (const auto map = impl_->maps.find(path.value()); map != impl_->maps.end()) {
            for (const auto& row : map->second.inputs.factions) if (key(row.name) == key(faction)) {
                if (row.playable && !row.neutral) {
                    const auto ai = impl_->ai_players.find(key(row.basic_ai));
                    const auto entries = ai == impl_->ai_players.end() ? MpLevelEntries{}
                        : mp_type_entries(impl_->difficulty_table.get(), ai->first);
                    level = choose_mp_ai_difficulty(entries, impl_->campaign_level).level;
                }
                break;
            }
        }
    }
    return campaign_battle_adjustment(*impl_->difficulty_table, side.owner, level, impl_->battle_ai_types, switched);
}

void StockSpaceEntry::auto_resolve_land_difficulty(const ConflictRecord& record, AutoResolveBattleContext& battle,
    const GameSession::BattleAiTypes& switched) const {
    // The factions of a prepared map are those of the campaign, so the planet's space map answers for its ground too.
    const auto planet = impl_->planet_maps.find(record.planet);
    for (auto& side : battle.sides) {
        if (const auto controller = switched.find(side.owner); controller != switched.end() && key(controller->second) == "HUMAN") {
            side.computer = false;
            for (auto& entry : side.roster) entry.learning_type.clear();
        }
        const auto owner = std::find_if(impl_->sides.begin(), impl_->sides.end(), [&](const auto& row) { return row.player == side.owner; });
        if (owner == impl_->sides.end()) continue;
        if (const auto adjustment = solver_adjustment(battle, side, owner->faction,
                planet == impl_->planet_maps.end() ? std::string{} : planet->second, switched)) {
            const auto scale = space_difficulty_scale(side.owner, *adjustment);
            side.difficulty = {scale.health, scale.shield, scale.damage};
        }
    }
}

void StockSpaceEntry::auto_resolve_context(const ConflictRecord& record, const gc::GalacticSnapshot& snapshot,
    AutoResolveBattleContext& battle, const GameSession::BattleAiTypes& switched) const {
    // WGT-06/07/08/40: walk the same member order and the same two admission paths as a fought battle.
    SpaceEntryInputs input;
    input.types = impl_->types;
    const auto visit = [&](auto&& self, const gc::FleetMember& member, unsigned depth) -> void {
        if (depth > 32) return; // same containment bound as resolve()
        if (std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& f) { return f.id == member.id; })) {
            input.roster_order.push_back(member.id);
            if (member.pathfinder) input.pathfinders.push_back(member.id);
        }
        const auto* type = impl_->type(member.type);
        if (!snapshot.movement() || !type || type->transport || type->squadron) return;
        for (const auto& contents : snapshot.movement()->contents) if (contents.container == member.id) {
            for (const auto& child : contents.children) self(self, child, depth + 1);
            break;
        }
    };
    for (const auto* fleet : ordered_space_fleets(record, snapshot))
        for (const auto& member : fleet->members) visit(visit, member, 0);
    auto level_count = record.station_level;
    if (snapshot.production()) for (const auto& planet : snapshot.production()->planets) if (planet.planet == record.planet) {
        level_count = planet.space_level > 0 ? static_cast<std::uint32_t>(planet.space_level) : 0;
        break;
    }
    // WIN-03, WRP-02, WR-43/44/86/87: the same faction and prevention facts as the prompt.
    const auto retreat = pending_retreat(record);
    if (!retreat) {
        battle.unavailable = true;
        battle.notes.insert(battle.notes.begin(), retreat.error().message);
        return;
    }
    for (auto& side : battle.sides) {
        const auto owner = std::find_if(impl_->sides.begin(), impl_->sides.end(),
            [&](const auto& row) { return row.player == side.owner; });
        if (owner == impl_->sides.end() || impl_->missing_caps.contains(side.owner)) {
            battle.unavailable = true;
            battle.notes.insert(battle.notes.begin(), "missing space side or tactical cap");
            return;
        }
        if (const auto controller = switched.find(side.owner); controller != switched.end() && key(controller->second) == "HUMAN") {
            side.computer = false;
            for (auto& entry : side.roster) entry.learning_type.clear();
        }
        // The gatherer stamped the live account's tech on every combatant of this owner.
        if (!side.roster.empty()) side.tech = side.roster.front().unit.tech;
        std::vector<std::string> levels;
        // WAR-41..44: retain the faction's actual lower levels, in level order.
        if (std::any_of(side.roster.begin(), side.roster.end(), [](const auto& entry) { return entry.unit.planet; }))
            for (std::uint32_t level = 1; level <= level_count; ++level) {
                const auto station = std::find_if(impl_->stations.begin(), impl_->stations.end(), [&](const auto& row) {
                    return row.level == level && key(row.faction) == key(owner->faction);
                });
                if (station == impl_->stations.end()) {
                    battle.unavailable = true;
                    battle.notes.insert(battle.notes.begin(), "missing station level " + std::to_string(level));
                    return;
                }
                levels.push_back(station->type);
            }
        const auto adjustment = solver_adjustment(battle, side, owner->faction, record.map_identity, switched);
        if (!populate_space_solver_side(record, input, *owner, &retreat.value(), levels,
            adjustment ? &*adjustment : nullptr, side, battle.notes)) {
            battle.unavailable = true;
            return;
        }
    }
}

core::Result<ResolvedConflictEntry> StockSpaceEntry::resolve(const ConflictRecord& record,
    const gc::GalacticSnapshot& snapshot, sim::EntityId first_free, const GameSession::BattleAiTypes& switched) const {
    std::optional<gc_profile::Scope> phase; // #9640: the hand-off's wall time by step (diagnostic counters only)
    phase.emplace(gc_profile::Phase::be_res_prep);
    if (const auto admitted = availability(record); !admitted)
        return core::Result<ResolvedConflictEntry>::failure(admitted.error());
    if (impl_->missing_caps.contains(record.invader) || impl_->missing_caps.contains(record.defender))
        return fail<ResolvedConflictEntry>("missing or invalid participating faction tactical cap");
    auto path = map_path(record.map_identity);
    if (!path) return core::Result<ResolvedConflictEntry>::failure(path.error());
    const auto map = impl_->maps.find(path.value());
    if (map == impl_->maps.end()) return fail<ResolvedConflictEntry>("selected planet map was not prepared");
    SpaceEntryInputs input; input.map = map->second.inputs; input.types = impl_->types; input.sides = impl_->sides;
    if (impl_->plan.mode() == CampaignSetupMode::multiplayer) for (auto& side : input.sides)
        side.human = std::any_of(snapshot.seats().begin(), snapshot.seats().end(), [&](const auto& seat) {
            return seat.active && seat.kind == gc::SeatKind::human && seat.player == side.player;
        });
    input.relations = impl_->relations;
    input.in_game_cinematics = impl_->in_game_cinematics;
    // WGT-123/WGS-89: copy authoritative live tables when the session supplies
    // them; prepared XML relationships are the frozen setup, never host policy.
    for (auto& relation : input.relations) {
        if (snapshot.control()) {
            const auto live = std::find_if(snapshot.control()->relations.begin(), snapshot.control()->relations.end(), [&](const auto& r) {
                return r.player == relation.player && r.other == relation.other;
            });
            if (live == snapshot.control()->relations.end()) return fail<ResolvedConflictEntry>("WGT-123 relationship seam: missing live ally relationship");
            relation.allied = live->allied;
        }
        if (snapshot.production() && snapshot.production()->nested_creation) {
            const auto& enemies = snapshot.production()->nested_creation->relations;
            const auto live = std::find_if(enemies.begin(), enemies.end(), [&](const auto& r) {
                return r.player == relation.player && r.other == relation.other;
            });
            if (live == enemies.end()) return fail<ResolvedConflictEntry>("WGT-123 relationship seam: missing live enemy relationship");
            relation.enemy = live->enemy;
        }
    }
    // Resolve companies to their explicit space-deployment type. Contained passengers
    // retain their own original type and persistent identity separately.
    units::UnitTables source_tables; source_tables.constants = input.map.tables->constants;
    for (const auto& type : input.types) if (std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& force) { return force.type == type.galactic; }))
        if (const auto* source = input.map.tables->find(type.tactical)) {
            source_tables.units.push_back(campaign::flagship_rating_source(*source));
        }
    for (const auto& note : input.map.tables->hardpoint_health_defaults)
        if (source_tables.find(note.object)) source_tables.hardpoint_health_defaults.push_back(note);
    core::LoadNoteBuffer source_load_notes;
    auto source_durability = units::durability_table(source_tables, nullptr, &source_load_notes);
    if (!source_durability) return core::Result<ResolvedConflictEntry>::failure(source_durability.error());
    for (auto& type : input.types) if (const auto* table = input.map.tables->find(type.tactical)) {
        if (const auto* profile = source_durability.value().find(battle::type_id(type.tactical))) {
            auto rating = sim::math::add(profile->max_hull, profile->max_shields);
            if (!rating) return core::Result<ResolvedConflictEntry>::failure(rating.error());
            type.source_flagship_rating = rating.value();
        } else if (const auto* rated = source_tables.find(type.tactical)) {
            // Authored non-positive hull: no durability row, the shields alone rate (#6076). Without shields the rating
            // stays unset, so the entry reports the type once as having no durability profile.
            if (const auto shields = campaign::flagship_shield_rating(*rated); shields > Fixed{})
                type.source_flagship_rating = shields;
        }
        if (!table->deployed_space_type.empty() && type.unique_space_unit.empty() && !type.attach_to_flagship) {
            type.purchase_type = battle::type_id(type.tactical);
            type.tactical = table->deployed_space_type;
        }
    }
    for (const auto& side : input.sides) {
        SpaceEntryUpgradePlayer player; player.player = side.player; player.faction = side.faction;
        const auto faction = std::find_if(input.map.factions.begin(), input.map.factions.end(), [&](const auto& f) { return key(f.name) == key(side.faction); });
        player.nonfirst_galaxy = impl_->nonfirst_upgrades;
        player.playable = faction != input.map.factions.end() && faction->playable;
        for (const auto& relation : input.relations)
            if (relation.player == side.player && relation.allied) player.allies.push_back(relation.other);
        for (const auto& planet : snapshot.planets()) if (planet.owner == side.player) {
            const auto at = impl_->global_upgrades.find(planet.id);
            if (at != impl_->global_upgrades.end()) player.galaxy.insert(player.galaxy.end(), at->second.begin(), at->second.end());
        }
        for (const auto& upgrade : record.upgrades) if (upgrade.owner == side.player && upgrade.holder == record.planet) {
            for (const auto& row : impl_->types) if (battle::type_id(row.tactical) == upgrade.type)
                player.planet.push_back(row.tactical);
        }
        input.upgrade_players.push_back(std::move(player));
    }
    auto conflict = record; conflict.map_identity = path.value();
    // WGT-100: the superweapon gate's planet facts. An unauthored planet is destroyable (stock authors only the three No rows;
    // the type default itself was checked in the debug build: destroyable).
    if (const auto destroyable = impl_->planet_destroyable_by_tsw.find(record.planet); destroyable != impl_->planet_destroyable_by_tsw.end())
        conflict.planet_destroyable_by_tsw = destroyable->second;
    if (snapshot.control()) for (const auto& row : snapshot.control()->planets) if (row.planet == record.planet) conflict.planet_destroyed = row.destroyed;
    // Planet entitlements create origin objects; purchased persistent upgrades
    // alone run the holder search. The immutable record retains both for return.
    std::erase_if(conflict.upgrades, [&](const auto& upgrade) { return upgrade.holder == record.planet; });
    const auto planet = std::find_if(snapshot.planets().begin(), snapshot.planets().end(), [&](const auto& p) { return p.id == record.planet; });
    if (planet == snapshot.planets().end()) return fail<ResolvedConflictEntry>("selected planet is absent");
    input.planet_owner = planet->owner;
    if (snapshot.control()) {
        const auto control = std::find_if(snapshot.control()->planets.begin(), snapshot.control()->planets.end(), [&](const auto& p) { return p.planet == record.planet; });
        // WGT-57, interim: the battle runs on the planet's authored map and only drops the planet backdrop. The
        // replacement props that retail creates in its place (Death_By_TSW_Replacements) are a later producer; a
        // destroyed planet never refuses a battle.
        if (control != snapshot.control()->planets.end() && control->destroyed) input.map.destroyed_planet_backdrop = true;
        if (control != snapshot.control()->planets.end()) input.built_structures = control->built_structures; // WGT-84
    }
    if (snapshot.production()) for (const auto& p : snapshot.production()->planets) if (p.planet == record.planet) {
        if (p.space_level < 0) return fail<ResolvedConflictEntry>("invalid live station level");
        conflict.station_level = static_cast<std::uint32_t>(p.space_level);
        input.station_galactic_type = p.starbase_type;
        if (const auto* type = impl_->type(p.starbase_type)) input.station_type = type->tactical;
        for (const auto& object : p.objects) if (object.kind == gc::ProductionKind::structure) {
            std::optional<std::uint32_t> remembered;
            const auto previous = std::find_if(record.structure_markers.begin(), record.structure_markers.end(), [&](const auto& row) { return row.first == object.id; });
            if (previous != record.structure_markers.end()) remembered = previous->second;
            input.structures.push_back({object.id, object.type, object.owner, remembered});
        }
    }
    if (conflict.station_level && input.station_type.empty()) {
        const auto side = std::find_if(input.sides.begin(), input.sides.end(), [&](const auto& s) { return s.player == conflict.defender; });
        if (side == input.sides.end()) return fail<ResolvedConflictEntry>("missing station owner faction");
        const auto station = std::find_if(impl_->stations.begin(), impl_->stations.end(), [&](const auto& s) {
            return s.level == conflict.station_level && key(s.faction) == key(side->faction);
        });
        if (station == impl_->stations.end()) return fail<ResolvedConflictEntry>("missing current faction station");
        input.station_type = station->type; input.station_galactic_type = station->galactic;
    }
    const auto fleets = ordered_space_fleets(record, snapshot);
    const auto visit = [&](auto&& self, gc::FleetMember member, const gc::Fleet& fleet, unsigned depth) -> core::Result<void> {
        if (depth > 32) return fail<void>("cyclic fleet contents");
        const auto* type = impl_->type(member.type);
        if (!type) return fail<void>("missing current fleet type binding");
        if (std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& f) { return f.id == member.id; })) {
            input.roster_order.push_back(member.id);
            if (member.pathfinder) input.pathfinders.push_back(member.id);
        }
        if (!snapshot.movement()) return core::Result<void>::success();
        const auto contents = std::find_if(snapshot.movement()->contents.begin(), snapshot.movement()->contents.end(), [&](const auto& c) { return c.container == member.id; });
        if (contents == snapshot.movement()->contents.end()) return core::Result<void>::success();
        for (const auto& child : contents->children) {
            if (type->transport) {
                const auto* passenger = impl_->type(child.type);
                if (!passenger) return fail<void>("missing passenger binding");
                SpaceEntryRider rider; rider.force = {child.id, child.type, fleet.owner, fleet.id};
                rider.force.hero = passenger->named_hero; rider.tactical = passenger->tactical; rider.transport = member.id;
                const auto contained = [&](auto&& recurse, sim::EntityId parent, unsigned level,
                    std::vector<tt::CarriedObject>& output) -> core::Result<void> {
                    if (level > 32) return fail<void>("cyclic passenger contents");
                    const auto nested = std::find_if(snapshot.movement()->contents.begin(), snapshot.movement()->contents.end(), [&](const auto& c) { return c.container == parent; });
                    if (nested == snapshot.movement()->contents.end()) return core::Result<void>::success();
                    for (const auto& object : nested->children) {
                        const auto* binding = impl_->type(object.type);
                        if (!binding) return fail<void>("missing nested passenger binding");
                        tt::CarriedObject carried; carried.entity_id = object.id;
                        carried.type_id = battle::type_id(binding->tactical);
                        carried.named_hero = binding->named_hero; carried.generic_hero = binding->generic_hero;
                        ConflictForce force{object.id, object.type, fleet.owner, fleet.id};
                        force.hero = binding->named_hero; force.tactical_type = carried.type_id; force.carrier = parent;
                        rider.member_forces.push_back(force);
                        auto result = recurse(recurse, object.id, level + 1, carried.members);
                        if (!result) return result;
                        output.push_back(std::move(carried));
                    }
                    return core::Result<void>::success();
                };
                if (auto result = contained(contained, child.id, depth + 1, rider.members); !result) return result;
                input.riders.push_back(std::move(rider));
            } else if (!type->squadron) {
                auto result = self(self, child, fleet, depth + 1); if (!result) return result;
            }
        }
        return core::Result<void>::success();
    };
    for (const auto* fleet : fleets) for (const auto& member : fleet->members) {
        auto result = visit(visit, member, *fleet, 0); if (!result) return core::Result<ResolvedConflictEntry>::failure(result.error());
    }
    const auto& raw = *map->second.tables;
    std::set<std::string> possible_roots;
    const auto add_binding = [&](const auto id) {
        const auto* type = impl_->type(id);
        if (!type) return;
        possible_roots.insert(key(type->tactical));
        if (!type->unique_space_unit.empty()) possible_roots.insert(key(type->unique_space_unit));
        if (!type->additional_structure.empty()) possible_roots.insert(key(type->additional_structure));
        if (!type->every_marker_type.empty()) possible_roots.insert(key(type->every_marker_type));
        for (const auto& escort : type->escorts) possible_roots.insert(key(escort));
    };
    for (const auto& force : conflict.forces) if (const auto* type = impl_->type(force.type); type && type->space_allowed) add_binding(force.type);
    if (!input.station_type.empty()) possible_roots.insert(key(input.station_type));
    const auto add_structure_output = [&](const SpaceEntryType& type) {
        if (type.special_weapon || (type.orbital && type.every_marker_type.empty()))
            possible_roots.insert(key(type.tactical));
        if (type.orbital && !type.every_marker_type.empty())
            possible_roots.insert(key(type.every_marker_type));
    };
    for (const auto& structure : input.structures) if (const auto* type = impl_->type(structure.type)) {
        // Ground structures remain entry metadata. Only their space outputs
        // participate in the tactical content consumed by prepare_space_entry.
        add_structure_output(*type);
        if (!type->additional_structure.empty()) {
            const auto added = std::find_if(input.types.begin(), input.types.end(), [&](const auto& row) {
                return key(row.tactical) == key(type->additional_structure);
            });
            if (added != input.types.end()) add_structure_output(*added);
        }
    }
    for (const auto& rider : input.riders) {
        // WGT-122: ordinary ground passengers retain identities inside the
        // authored transport, without becoming spatial space-content roots.
        // Prepared passengers (including heroes and their effects) still bind
        // their tactical metadata and any unique ship normally.
        const auto passenger_binding = [&](const auto id) {
            const auto* type = impl_->type(id);
            if (type && (raw.find(type->tactical) || type->named_hero || type->generic_hero
                || type->attach_to_flagship || !type->unique_space_unit.empty())) add_binding(id);
        };
        passenger_binding(rider.force.type);
        for (const auto& member : rider.member_forces) passenger_binding(member.type);
    }
    std::set<std::string> upgrade_roots;
    for (const auto& upgrade : record.upgrades) add_type_root(raw, upgrade.type, upgrade_roots);
    std::set<tt::TypeId> kept_children;
    for (const auto& row : input.built_structures) { add_type_root(raw, row.type, upgrade_roots); kept_children.insert(row.type); }
    add_construction_roots(raw, kept_children, upgrade_roots);
    for (const auto& planet_row : snapshot.planets()) if (planet_row.owner == record.invader || planet_row.owner == record.defender) {
        const auto at = impl_->global_upgrades.find(planet_row.id);
        if (at != impl_->global_upgrades.end()) for (const auto& name : at->second) upgrade_roots.insert(key(name));
    }
    possible_roots.insert(upgrade_roots.begin(), upgrade_roots.end());
    phase.emplace(gc_profile::Phase::be_res_reach_possible);
    auto possible = reachable_tables(Reachability(raw), std::move(possible_roots), input.map.placements, false);
    if (!possible) return core::Result<ResolvedConflictEntry>::failure(possible.error());
    input.map.tables = &possible.value();
    phase.emplace(gc_profile::Phase::be_res_prepare);
    auto prepared = prepare_space_entry(conflict, input, first_free, impl_->plan.galaxy().seed);
    if (!prepared) return core::Result<ResolvedConflictEntry>::failure(prepared.error());
    phase.emplace(gc_profile::Phase::be_res_reach_selected);
    auto selected = conflict_tables(raw, prepared.value().conflict, impl_->story_types, input.map.placements, upgrade_roots);
    if (!selected) return core::Result<ResolvedConflictEntry>::failure(selected.error());
    input.map.tables = &selected.value();
    // One hash for every start and content build of the entry below (each used to hash the same closure again, #9742).
    skirmish::remember_tables_identity(input.map, units::content_identity(selected.value()));
    phase.emplace(gc_profile::Phase::be_res_build);
    // WST-45: bind a solo mission's story before deciding which starting relations to record.
    if (!record.story_plot.empty() && impl_->plan.mode() != CampaignSetupMode::multiplayer)
        conflict.tactical.story = tt::StoryBattleSetup{};
    auto entry = build_space_entry(conflict, input, first_free, impl_->plan.galaxy().seed);
    if (!entry) return core::Result<ResolvedConflictEntry>::failure(entry.error());
    std::vector<std::string> slot_infos; // one line per AI slot (#8171), published at info level
    if (!impl_->campaign_difficulty.empty() && impl_->plan.rules_flavour() == CampaignRulesFlavour::multiplayer && entry.value().conflict.tactical.skirmish) {
        for (auto& slot : entry.value().conflict.tactical.skirmish->slots) {
            if (slot.human) continue;
            const auto side = std::find_if(input.sides.begin(), input.sides.end(), [&](const auto& row) { return row.player == slot.player; });
            if (side == input.sides.end()) return fail<ResolvedConflictEntry>("missing MP tactical AI side");
            const auto faction = std::find_if(input.map.factions.begin(), input.map.factions.end(),
                [&](const auto& row) { return key(row.name) == key(side->faction); });
            if (faction == input.map.factions.end() || !faction->playable || faction->neutral) continue;
            // #8171: the agreed LEVEL is looked up in this faction's OWN player type, never matched by entry name. A faction
            // whose type is unknown, or authors no entry for the level, runs its Normal entry, else the engine default; the
            // slot is never refused over its difficulty. The decision reads only frozen preparation data and the conflict,
            // so every peer derives the same slot level (it enters the shared conflict record and its hash).
            const auto type = impl_->ai_players.find(key(faction->basic_ai));
            const MpLevelEntries entries = type == impl_->ai_players.end() ? MpLevelEntries{}
                : mp_type_entries(impl_->difficulty_table.get(), type->first);
            const auto chosen = choose_mp_ai_difficulty(entries, impl_->campaign_level);
            slot.difficulty = chosen.level;
            slot_infos.push_back("multiplayer AI slot for player " + std::to_string(slot.player) + ": faction "
                + faction->name + ", player type " + (type == impl_->ai_players.end() ? "(none: '" + faction->basic_ai + "' is not authored)" : type->first)
                + ", agreed level " + std::string(tt::to_string(impl_->campaign_level)) + ", adjustment "
                + (chosen.adjustment.empty() ? std::string("engine default") : chosen.adjustment)
                + (chosen.source == MpAiDifficulty::Source::level_entry ? ""
                    : chosen.source == MpAiDifficulty::Source::normal_entry ? " (the type has no entry for that level: its Normal entry)"
                    : " (the type has no entry for that level or for Normal: engine default)"));
        }
    }
    // WGT-128: a solo campaign's AI slots run at the campaign's level.
    if (!impl_->campaign_difficulty.empty() && impl_->plan.rules_flavour() != CampaignRulesFlavour::multiplayer && entry.value().conflict.tactical.skirmish)
        for (auto& slot : entry.value().conflict.tactical.skirmish->slots) if (!slot.human) slot.difficulty = impl_->campaign_level;
    // WGT-128: every side but a human one that holds an AI player fights at its level (its slot's, else the campaign's) through
    // its own AI player type's entry; the story sides' `None` type maps the three levels to the stock adjustments.
    const auto adjustment_of = [&](const tt::PlayerId player, const bool human) -> std::optional<tt::StoryDifficulty> {
        if (human || !impl_->difficulty_table || impl_->campaign_difficulty.empty()) return std::nullopt;
        auto level = impl_->campaign_level;
        if (const auto& scene = entry.value().conflict.tactical.skirmish)
            for (const auto& slot : scene->slots) if (slot.player == player && !slot.human) level = slot.difficulty;
        const auto adjustment = campaign_battle_adjustment(*impl_->difficulty_table, player, level, impl_->battle_ai_types, switched);
        if (!adjustment) return std::nullopt;
        return campaign_battle_scales(*adjustment);
    };
    entry.value().conflict.upgrades = record.upgrades;
    phase.emplace(gc_profile::Phase::be_res_rules);
    if (!snapshot.player_economy()) return fail<ResolvedConflictEntry>("missing live campaign ledger");
    SpaceRuleInputs rules;
    // WGCH-204/205: copy the location state at child creation, never consult a paused parent in battle.
    if (const auto* corruption = snapshot.economy_corruption()) {
        const auto location = std::find_if(corruption->planets.begin(), corruption->planets.end(),
            [&](const auto& row) { return row.planet == record.planet; });
        rules.corrupted = location != corruption->planets.end()
            && location->corruption != gc::corruption_fixture::Type::none;
    }
    rules.reserve_order = prepared.value().reserve_order;
    std::map<sim::EntityId, tt::UnitState> reserve_carriers;
    for (const auto& rider : input.riders) {
        const auto force = std::find_if(entry.value().conflict.forces.begin(), entry.value().conflict.forces.end(), [&](const auto& f) { return f.id == rider.force.id; });
        if (force == entry.value().conflict.forces.end() || force->role != ForceRole::reinforcement) continue;
        const auto* type = impl_->type(force->type);
        tt::CarriedObject carried; carried.entity_id = force->id; carried.type_id = force->tactical_type;
        carried.named_hero = type->named_hero; carried.generic_hero = type->generic_hero; carried.members = rider.members;
        auto& carrier = reserve_carriers[rider.transport]; carrier.entity_id = rider.transport;
        if (!tt::contain_object(carrier, carried, false)) return fail<ResolvedConflictEntry>("reserve passenger attachment failed");
    }
    for (auto& [id, carrier] : reserve_carriers) rules.reserve_attachments.push_back({id, std::move(carrier.contained)});
    rules.upgrades = entry.value().scene_upgrades;
    for (const auto& side : input.sides) if (side.player == record.invader || side.player == record.defender
        || std::any_of(rules.upgrades.begin(), rules.upgrades.end(), [&](const auto& row) { return row.owner == side.player; })) {
        const auto account = std::find_if(snapshot.player_economy()->players.begin(), snapshot.player_economy()->players.end(), [&](const auto& p) { return p.player == side.player; });
        if (account == snapshot.player_economy()->players.end() || account->current_tech < 0 || account->maximum_tech < 0
            || account->current_tech > std::numeric_limits<std::uint32_t>::max() || account->maximum_tech > std::numeric_limits<std::uint32_t>::max())
            return fail<ResolvedConflictEntry>("invalid live campaign account");
        SpaceRulePlayer player; player.player = side.player; player.credits = account->credits;
        player.tech = static_cast<std::uint32_t>(account->current_tech); player.max_tech = static_cast<std::uint32_t>(account->maximum_tech);
        player.owned_planets = static_cast<std::uint32_t>(std::count_if(snapshot.planets().begin(), snapshot.planets().end(), [&](const auto& p) { return p.owner == side.player; }));
        const auto controller = switched.find(side.player);
        player.ai = !side.human && (controller == switched.end() || key(controller->second) != "HUMAN");
        if (const auto& control = snapshot.control())
            player.tutorial = std::any_of(control->players.begin(), control->players.end(),
                [&](const auto& row) { return row.player == side.player && row.tutorial; });
        if (const auto adjustment = adjustment_of(side.player, side.human)) {
            player.credit_multiplier = adjustment->credits;
            player.build_time_multiplier = adjustment->build_time;
        }
        if (side.player != record.invader && side.player != record.defender) player.strategic_credit_cap = account->credit_cap;
        for (const auto& [owner, yaw] : prepared.value().reinforcement_facing) if (owner == side.player) player.reinforcement_yaw = yaw;
        rules.players.push_back(player);
    }
    auto decorated = apply_space_rules(entry.value(), input.map, rules);
    if (!decorated) return core::Result<ResolvedConflictEntry>::failure(decorated.error());
    if (const auto* market = snapshot.economy_corruption()) {
        tt::MarketAbilityPolicy policy;
        for (const auto& item : market->items) policy.items.push_back({item.id, item.ability_names});
        for (const auto& player : market->players) {
            tt::MarketAbilityOwner owner;
            owner.player = player.player;
            owner.purchased.assign(player.unlocks.begin(), player.unlocks.end());
            policy.owners.push_back(std::move(owner));
        }
        entry.value().conflict.tactical.campaign->market_abilities = std::move(policy);
    }
    auto& scales = entry.value().conflict.tactical.campaign->difficulty;
    for (const auto& scene_player : entry.value().conflict.tactical.players) {
        const auto owner = impl_->active_owner(scene_player);
        if (!owner) continue;
        const auto side = std::find_if(input.sides.begin(), input.sides.end(), [&](const auto& row) { return row.player == owner; });
        const auto adjustment = adjustment_of(owner, side == input.sides.end() || side->human);
        if (!adjustment) continue;
        const tt::DifficultyScale scale{scene_player.player_id, adjustment->hull, adjustment->shields, adjustment->damage};
        if (scale != tt::DifficultyScale{scene_player.player_id}) scales.push_back(scale);
    }
    // WGT-21: unique passenger ships count population, though their temporary
    // force role intentionally has no persistent fleet-parent validation.
    auto& registered = entry.value().conflict.tactical.campaign->population_registered;
    // WGT-19: a galactic transport enters as itself with its passengers still inside and registers no population; only a
    // plain object registers its own type's value. An occupied hero ship (Tyber's Peacebringer, Boba Fett's Slave I) counts
    // nothing, and neither does any superweapon (WGT-20), also when a side brings several.
    std::erase_if(registered, [&](const sim::EntityId id) {
        const auto force = std::find_if(entry.value().conflict.forces.begin(), entry.value().conflict.forces.end(),
            [id](const auto& row) { return row.id == id; });
        if (force == entry.value().conflict.forces.end() || force->role != ForceRole::deployed) return false;
        const auto* type = impl_->type(force->type);
        return type != nullptr && (type->transport || (type->superweapon && !type->squadron));
    });
    for (const auto& force : entry.value().conflict.forces) if (force.role == ForceRole::escort && force.destroy_after_tactical
        && std::any_of(entry.value().conflict.forces.begin(), entry.value().conflict.forces.end(), [&](const auto& rider) {
            return rider.role == ForceRole::rider && rider.carrier == force.id;
        })) registered.push_back(force.id);
    // WGT-126: a squadron the battle's map places for a side with an account is replaced by its craft at load, and they count
    // toward that side's population (the squadron's value, shared by its craft); a ship the map places counts nothing.
    const auto& accounts = entry.value().conflict.tactical.campaign->players;
    const auto& setup_units = entry.value().conflict.tactical.units;
    for (const auto& unit : entry.value().start.units) {
        if (unit.role != battle::UnitRole::map_object && unit.role != battle::UnitRole::placed) continue;
        if (std::none_of(accounts.begin(), accounts.end(), [&](const auto& row) { return row.player == unit.state.owner; })) continue;
        const auto type = std::find_if(raw.units.begin(), raw.units.end(),
            [&](const auto& row) { return battle::type_id(row.id) == unit.state.type_id; });
        if (type == raw.units.end() || type->members.empty()
            || units::population_in_space(type->production.population_value, type->production.space_override_population_value) == 0U) continue;
        if (std::any_of(setup_units.begin(), setup_units.end(), [&](const auto& row) { return row.entity_id == unit.state.entity_id; }))
            registered.push_back(unit.state.entity_id);
    }
    std::sort(registered.begin(), registered.end());
    registered.erase(std::unique(registered.begin(), registered.end()), registered.end());
    // The final record includes only upgrades that found a holder. Derive its
    // exact closure again so restore/AI/presentation need no mutable cache or GC snapshot.
    phase.emplace(gc_profile::Phase::be_res_reach_exact);
    // a battle that permits debug commands also binds the types a debug creation may name when the game wants them (an online game:
    // the agreed flag, the same on every peer; a local game: the console switch the plan carries); the content identity below
    // records the choice.
    entry.value().conflict.tactical.space_fleet_grouping = impl_->plan.galaxy().space_fleet_grouping;
    entry.value().conflict.tactical.debug_permitted = sim::galactic::debug_console_permitted(impl_->plan.galaxy());
    const bool debug_types = impl_->wants_debug_types(entry.value().conflict);
    auto exact_roots = record_roots(raw, entry.value().conflict, impl_->story_types);
    auto exact = conflict_tables(raw, entry.value().conflict, impl_->story_types, input.map.placements, {},
        debug_types ? &impl_->debug_types(raw) : nullptr);
    if (!exact) return core::Result<ResolvedConflictEntry>::failure(exact.error());
    input.map.tables = &exact.value();
    const auto exact_identity = units::content_identity(exact.value());
    skirmish::remember_tables_identity(input.map, exact_identity);
    entry.value().conflict.tactical.content_identity = exact_identity;
    entry.value().conflict.tactical.native_scene = native_scene_selection(impl_->replay_source, exact.value());
    record_network_conflict(entry.value().conflict, snapshot.multiplayer()); // WGT-30
    // TSW-17: the galaxy is paused during the battle, so the leader kill (WGT-102) is decided here, once, for the owner of the
    // conflict's super weapon; the battle only carries the answer.
    if (auto& tsw = entry.value().conflict.tactical.tsw; tsw && tsw->conflict) {
        const auto& forces = entry.value().conflict.forces;
        const auto weapon = std::find_if(forces.begin(), forces.end(),
            [&](const auto& force) { return record.superweapon && force.id == record.superweapon; });
        if (weapon != forces.end() && gc::tactical_obliteration_kills_leader(snapshot, weapon->owner, record.planet))
            tsw->conflict->leader_kill_winner = weapon->owner;
    }
    phase.emplace(gc_profile::Phase::be_res_content);
    auto rebound = space_entry_content(entry.value().conflict.tactical, input.map);
    if (!rebound) return core::Result<ResolvedConflictEntry>::failure(rebound.error());
    if (auto rules_bound = bind_space_rules(entry.value().conflict.tactical, input.map, rebound.value()); !rules_bound)
        return core::Result<ResolvedConflictEntry>::failure(rules_bound.error());
    // WST-35: a battle-start plot can still need the rows omitted from an ordinary setup.
    rebound.value().combat.campaign_relations = std::move(entry.value().content.combat.campaign_relations);
    entry.value().content = std::move(rebound).value();
    core::LoadNoteCollector source_note_collector;
    source_note_collector.merge(source_load_notes);
    for (const auto& note : entry.value().content.load_notes) source_note_collector.append(note);
    entry.value().content.load_notes = source_note_collector.snapshot();
    phase.emplace(gc_profile::Phase::be_res_bind);
    if (auto bound = impl_->returning.bind(entry.value().conflict, entry.value().content); !bound)
        return core::Result<ResolvedConflictEntry>::failure(bound.error());
    entry.value().start.setup = entry.value().conflict.tactical;
    if (!impl_->campaign_difficulty.empty()) for (auto& player : entry.value().start.players) {
        const auto& slots = entry.value().conflict.tactical.skirmish->slots;
        const auto slot = std::find_if(slots.begin(), slots.end(), [&](const auto& row) { return row.player == player.player.player_id; });
        if (!player.human && slot != slots.end()) player.difficulty = slot->difficulty;
    }
    {
        auto resolved = std::make_shared<const Impl::ResolvedTables>(Impl::ResolvedTables{
            entry.value().conflict.tactical.skirmish ? entry.value().conflict.tactical.skirmish->map : std::string{},
            std::move(exact_roots), !entry.value().conflict.story_plot.empty(), debug_types, exact_identity, std::move(exact.value())});
        const std::lock_guard lock(impl_->presentation_mutex);
        impl_->presentation_start = entry.value().start;
        impl_->resolved_tables = std::move(resolved);
    }
    return core::Result<ResolvedConflictEntry>::success({std::move(entry.value().conflict), std::move(entry.value().content),
        std::move(entry.value().notes), std::move(slot_infos)});
}

core::Result<tt::TacticalContent> StockSpaceEntry::content(const ConflictRecord& record) const {
    if (!record.tactical.skirmish) return fail<tt::TacticalContent>("record has no resolved tactical scene");
    const auto map = impl_->maps.find(record.tactical.skirmish->map);
    if (map == impl_->maps.end()) return fail<tt::TacticalContent>("recorded map was not prepared");
    const auto resolved = impl_->resolved_tables_for(record, *map->second.tables); // the entry just resolved: same closure, already hashed
    std::optional<units::UnitTables> derived;
    if (!resolved) {
        auto tables = impl_->record_tables(*map->second.tables, record, map->second.inputs.placements);
        if (!tables) return core::Result<tt::TacticalContent>::failure(tables.error());
        derived = std::move(tables).value();
    }
    auto inputs = map->second.inputs; inputs.tables = resolved ? &resolved->tables : &*derived;
    if (resolved) skirmish::remember_tables_identity(inputs, resolved->identity);
    auto content = space_entry_content(record.tactical, inputs);
    if (!content) return content;
    if (record.tactical.campaign) {
        auto bound = bind_space_rules(record.tactical, inputs, content.value());
        if (!bound) return core::Result<tt::TacticalContent>::failure(bound.error());
    }
    if (auto bound = impl_->returning.bind(record, content.value()); !bound)
        return core::Result<tt::TacticalContent>::failure(bound.error());
    return content;
}
core::Result<void> StockSpaceEntry::bind_game(GameSession& game) const {
    game.set_hero_defeat_resolver(impl_->returning.hero);
    return impl_->returning.bind_game(game);
}
core::Result<PendingRetreatRules> StockSpaceEntry::pending_retreat(const ConflictRecord& record) const {
    // Ability data does not depend on the map: prefer the planet's own prepared map, else any prepared one. Without prepared
    // tables an INTERDICT could not be ruled out, so the retreat is refused rather than offered blind.
    const units::UnitTables* tables{};
    if (const auto planet = impl_->planet_maps.find(record.planet); planet != impl_->planet_maps.end())
        if (const auto map = impl_->maps.find(planet->second); map != impl_->maps.end() && map->second.tables) tables = map->second.tables.get();
    if (!tables) for (const auto& [name, map] : impl_->maps) { (void)name; if (map.tables) { tables = map.tables.get(); break; } }
    if (!tables) return fail<PendingRetreatRules>("no prepared unit tables to read retreat prevention from");
    if (!impl_->returning.pending_retreat) return fail<PendingRetreatRules>("retreat rules are not prepared");
    return impl_->returning.pending_retreat(record, *tables);
}
core::Result<std::optional<RecordedAdmission>> StockSpaceEntry::corruption_mission(const gc::GalacticSnapshot& snapshot,
    const gc::LiveCorruptionMission& mission, const gc::CorruptionChoice& choice, const sim::EntityId first_free) const {
    using R = core::Result<std::optional<RecordedAdmission>>;
    if (!impl_ || choice.mode != 2 || choice.map.empty()) return R::success({});
    if (first_free == std::numeric_limits<sim::EntityId>::max()) return fail<std::optional<RecordedAdmission>>("conflict allocator exhausted");
    const auto planet = std::find_if(snapshot.planets().begin(), snapshot.planets().end(), [&](const auto& p) { return p.id == mission.planet; });
    if (planet == snapshot.planets().end()) return R::success({});
    // WGCH-126: the actor's current owner invades and the planet's owner is the map defender. No galactic force enters
    // (player persistence is off): both sides fight with what the mission map places for them.
    ConflictRecord record;
    record.id = first_free; record.layer = BattleLayer::space; record.planet = mission.planet;
    record.invader = mission.player; record.defender = planet->owner;
    record.corruption_mission = true; record.map_identity = choice.map;
    record.story_plot = choice.script; // runs in the battle like a story battle's plot (WGCH-197, WST-45)
    record.tactical.first_free_entity_id = first_free + 1;
    record.tactical.content_identity = impl_->plan.galaxy().content_identity;
    for (const auto& seat : snapshot.seats()) if (seat.active)
        record.seats.push_back({seat.seat_id, seat.player == record.invader || seat.player == record.defender ? seat.player : 0});
    // #7466: the very predicate the pre-debit probe asked (WGCH-197/199). A choice it accepts is built here, so the service
    // never refuses a mission the player was already charged for. The record has no forces, so this is also availability.
    if (!corruption_mission_ready(choice, record.invader, record.defender)) return R::success({});
    // WGCH-219: the mission waits behind the pending battle banner until the player presses its one button, Begin.
    Arbitration arbitration; arbitration.route = ConflictRoute::pending_tactical; arbitration.forced_tactical = true;
    return R::success(RecordedAdmission{0, std::move(record), arbitration});
}
bool StockSpaceEntry::corruption_mission_ready(const gc::CorruptionChoice& choice, const gc::PlayerId invader,
    const gc::PlayerId defender) const {
    // Two different, real sides (the conflict queue refuses anything else, #7466), a space choice with a map, and caps.
    if (!impl_ || choice.mode != 2 || choice.map.empty() || !invader || !defender || invader == defender
        || impl_->missing_caps.contains(invader) || impl_->missing_caps.contains(defender)) return false;
    const auto path = map_path(choice.map);
    if (!path) return false;
    const auto at = impl_->maps.find(path.value());
    return at != impl_->maps.end() && !at->second.refusal;
}
core::Result<void> StockSpaceEntry::decorate_result(const ConflictRecord& record,
    const tt::TacticalSession& battle, BattleResult& result) const {
    if (!record.tactical.skirmish) return fail<void>("unresolved return scene");
    const auto map = impl_->maps.find(record.tactical.skirmish->map);
    if (map == impl_->maps.end()) return fail<void>("return map was not prepared");
    auto tables = impl_->record_tables(*map->second.tables, record, map->second.inputs.placements);
    if (!tables) return core::Result<void>::failure(tables.error());
    auto returned = space_rule_return(record.tactical, tables.value(), battle.snapshot()->economy());
    if (!returned) return core::Result<void>::failure(returned.error());
    result.credits = std::move(returned.value().credits);
    result.bounties = collected_salvage(battle.ledgers());
    result.upgrades.clear();
    for (const auto& upgrade : returned.value().upgrades) {
        const auto holder = std::find_if(record.tactical.units.begin(), record.tactical.units.end(), [&](const auto& unit) {
            return unit.entity_id == upgrade.holder;
        });
        if (holder != record.tactical.units.end() && holder->type_id == upgrade.type) continue;
        result.upgrades.push_back({upgrade.type, upgrade.holder, upgrade.owner});
    }
    // WGCH-163: the planet's entitlement survives the child; origin modifiers
    // are recreated next time, never converted into purchased-holder entries.
    for (const auto& kept : record.upgrades) if (kept.holder == record.planet) result.upgrades.push_back(kept);
    // WGT-14: a row with no upgrade object in this layer was never instantiated, so it stays in the planet's list.
    for (const auto& kept : space_entry_unbound_upgrades(record, *map->second.tables)) result.upgrades.push_back(kept);
    std::sort(result.upgrades.begin(), result.upgrades.end(), [](const auto& a, const auto& b) {
        return std::tuple{a.owner, a.holder, a.type} < std::tuple{b.owner, b.holder, b.type};
    });
    result.upgrades.erase(std::unique(result.upgrades.begin(), result.upgrades.end()), result.upgrades.end());
    return core::Result<void>::success();
}
core::Result<TacticalBuiltChanges> StockSpaceEntry::built_changes(const ConflictRecord& record, const tt::TacticalSession& battle,
    const std::span<const tt::StandingPadChild> before, const std::span<const std::pair<sim::EntityId, tt::PlayerId>> gone) const {
    if (!record.tactical.skirmish) return fail<TacticalBuiltChanges>("unresolved battle scene");
    const auto map = impl_->maps.find(record.tactical.skirmish->map);
    if (map == impl_->maps.end()) return fail<TacticalBuiltChanges>("battle map was not prepared");
    return core::Result<TacticalBuiltChanges>::success(
        tactical_built_changes(*map->second.tables, map->second.inputs.placements, battle, before, gone));
}
std::optional<core::Diagnostic> space_entry_ai_module_refusal(
    const std::map<std::string, core::Diagnostic>& refusals, const script::foc::AiSetup& setup) {
    const auto object_roots = script::foc::object_script_modules(setup);
    const auto strict_roots = script::foc::required_modules(setup, false);
    // Owner rule 2026-12-08: a freestore the authored AI names that no mounted file holds is a script that cannot load. Retail
    // reports it and fights the battle without it (rig 12-07/12-08: an absent script is reported, the game goes on), so it is
    // optional exactly as an absent object root is (the skirmish routes do the same, src/skirmish/ai.cpp); prepare_session
    // then reports it and that player has no freestore. Only an absent file counts: any other read error is the host's and refuses.
    std::set<std::string> optional_freestores;
    for (const auto& player : setup.players)
        if (player.ai) optional_freestores.insert(script::foc::freestore_module(setup, player));
    for (const auto& path : script::foc::required_modules(setup)) {
        const auto refusal = refusals.find(path);
        if (refusal == refusals.end()) continue;
        const bool absent_root = refusal->second.code == vfs::diagnostic_codes::not_found
            && ((object_roots.contains(path) && std::find(strict_roots.begin(), strict_roots.end(), path) == strict_roots.end())
                || optional_freestores.contains(path));
        if (!absent_root) return refusal->second;
    }
    return std::nullopt;
}
core::Result<script::foc::PreparedAiSession> StockSpaceEntry::prepare_ai(const ConflictRecord& record, GalacticParentQuery parent_query,
    std::shared_ptr<script::foc::AiJournal> journal, std::shared_ptr<script::foc::CampaignGlobals> globals,
    const GameSession::StoryBattleHooks* story) const {
    if (!record.tactical.skirmish) return fail<script::foc::PreparedAiSession>("unresolved AI scene");
    const auto map = impl_->maps.find(record.tactical.skirmish->map);
    if (map == impl_->maps.end()) return fail<script::foc::PreparedAiSession>("AI map was not prepared");
    // The entry resolved this record earlier in the same step: its closure and identity serve the AI too, as they do the
    // presentation (#9742, #12688). Only a restored battle derives them again.
    const auto resolved = impl_->resolved_tables_for(record, *map->second.tables);
    std::optional<units::UnitTables> derived;
    if (!resolved) {
        auto made = impl_->record_tables(*map->second.tables, record, map->second.inputs.placements);
        if (!made) return core::Result<script::foc::PreparedAiSession>::failure(made.error());
        derived = std::move(made).value();
    }
    const units::UnitTables& tables = resolved ? resolved->tables : *derived;
    auto inputs = map->second.inputs; inputs.tables = &tables;
    if (resolved) skirmish::remember_tables_identity(inputs, resolved->identity);
    battle::BattleStart start; start.setup = record.tactical; start.match = record.tactical.skirmish->match;
    std::map<tt::PlayerId, gc::PlayerId> owners;
    std::optional<tt::PlayerId> local; // PG: Find_Player("local"), the first human slot, standby AI or not
    for (const auto& player : record.tactical.players) {
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(), [&](const auto& row) {
            return battle::faction_id(row.name) == player.faction_id;
        });
        if (faction == inputs.factions.end()) return fail<script::foc::PreparedAiSession>("unbound AI faction");
        battle::StartPlayer p; p.player = player; p.faction = faction->name;
        const auto slot = std::find_if(record.tactical.skirmish->slots.begin(), record.tactical.skirmish->slots.end(), [&](const auto& row) { return row.player == player.player_id; });
        p.lobby = slot != record.tactical.skirmish->slots.end(); p.human = p.lobby && slot->human;
        if (!local && p.human) local = player.player_id;
        if (p.lobby && !p.human) p.difficulty = slot->difficulty;
        // WGT-124: a story battle's other sides (WST-120) hold no slot but keep the AI player their galactic player holds.
        const auto owner = impl_->active_owner(player);
        owners.emplace(player.player_id, owner);
        if (!p.lobby && impl_->ai_profiles.contains(owner))
            if (const auto type = impl_->battle_ai_types.find(owner); type != impl_->battle_ai_types.end())
                p.ai_player_type = type->second;
        if (record.tactical.controllers && p.lobby) {
            // Prepare a dormant, authored fallback for opt-in sides. Completed
            // child policy admits its service only after the last human leaves.
            const bool fallback = std::any_of(record.tactical.controllers->seats.begin(), record.tactical.controllers->seats.end(),
                [&](const auto& row) { return row.player == player.player_id && row.kind == sim::SeatKind::ai; });
            if (fallback) {
                // #10600: a held faction's fallback plays at the campaign's level, as an AI side does (WGT-128).
                p.difficulty = slot->human && !impl_->campaign_difficulty.empty() ? impl_->campaign_level : slot->difficulty;
                p.human = false;
            }
        }
        start.players.push_back(std::move(p));
    }
    // BHR-01: a map hint names the unit the battle starts with for its record (the piracy mission's station is one), so the
    // script's Find_Hint answers that live object; only a hint with no unit behind it stays a view-only row.
    auto actors = space_entry_presentation_start(record, inputs);
    if (!actors) return core::Result<script::foc::PreparedAiSession>::failure(actors.error());
    start.units = std::move(actors.value().units);
    auto setup = skirmish::ai_setup(start, inputs, tables);
    if (local && !inputs.local_player) setup.local_player = local;
    // WGT-124: an AI side runs the AI player its galactic player holds, not its faction's Basic_AI; a side whose player
    // holds none runs no battle AI. A human side's dormant fallback keeps the faction's Basic_AI.
    for (auto& entry : setup.players) {
        if (!entry.ai) continue;
        const auto slot = std::find_if(record.tactical.skirmish->slots.begin(), record.tactical.skirmish->slots.end(),
            [&](const auto& row) { return row.player == entry.player; });
        if (slot == record.tactical.skirmish->slots.end()) {
            if (!entry.player_type.empty() && !impl_->campaign_difficulty.empty()) entry.difficulty = impl_->campaign_level; // WGT-128
            continue;
        }
        if (slot->human) continue;
        const auto type = impl_->battle_ai_types.find(entry.player);
        if (type != impl_->battle_ai_types.end()) { entry.player_type = type->second; continue; }
        entry.ai = false; entry.player_type.clear(); entry.difficulty = tt::AiLevel::normal;
    }
    // WGS-136: the reward names the actual type at service time. Start from the paused campaign's profiles.
    const auto has_profile = [&](gc::PlayerId id) {
        if (story) if (const auto changed = story->switched_types.find(id); changed != story->switched_types.end())
            return key(changed->second) != "HUMAN";
        return impl_->ai_profiles.contains(id);
    };
    if (story) {
        setup.switches_control = story->switches_control;
        if (setup.switches_control && impl_->difficulty_table && !impl_->campaign_difficulty.empty())
            setup.switch_difficulty = [table = impl_->difficulty_table](const script::foc::AiPlayer& side) {
                if (!side.ai) return tt::StoryDifficulty{};
                return campaign_battle_scales(table->resolve(side.player_type, side.difficulty));
            };
        for (auto& entry : setup.players) {
            if (!entry.ai && !impl_->campaign_difficulty.empty()) entry.difficulty = impl_->campaign_level;
            const auto switched = story->switched_types.find(owners.at(entry.player));
            if (switched == story->switched_types.end() || entry.human) continue;
            entry.human = key(switched->second) == "HUMAN";
            entry.ai = !entry.human;
            entry.player_type = entry.ai ? switched->second : std::string{};
        }
    }
    // SOS-48: the profile is the campaign's, not the battle's: a human side has one if the campaign assigns it a type, a side a human
    // took over keeps its own, and the dormant Basic_AI fallback of a human side is none.
    for (auto& entry : setup.players) {
        entry.profile = has_profile(owners.at(entry.player));
        setup.campaign_players.push_back({entry.faction, entry.player, entry.profile});
    }
    setup.journal = std::move(journal);
    setup.xml = impl_->ai_xml;
    setup.evaluate_in_galactic_context = std::move(parent_query);
    setup.campaign_globals = std::move(globals); // L-55 (#8532): the battle continues the campaign's registry
    setup.galactic_planets.assign(impl_->planets.begin(), impl_->planets.end());
    std::sort(setup.galactic_planets.begin(), setup.galactic_planets.end());
    // Older battles can lack tactical owners. Retain their lookup-only handles where the ID is free.
    for (const auto& [id, name] : impl_->active_names) {
        const auto faction = script::foc::ai::upper_case(name);
        if (std::none_of(setup.players.begin(), setup.players.end(), [&](const auto& entry) {
                return entry.player == id || entry.faction == faction;
            })) setup.campaign_players.push_back({faction, id, has_profile(id)});
    }
    configure_space_ai(setup, record);
    // #11879: every battle of a network campaign is a network battle, whichever sides fight it.
    setup.multiplayer = impl_->plan.mode() == CampaignSetupMode::multiplayer;
    if (story) { setup.story_plots = story->link; setup.wrap_engine = story->wrap; } // WST-45/55
    if (story && story->types) story->types(setup.content.catalog_types);
    setup.campaign_can_retreat = [](const tt::TacticalSnapshot& snapshot, tt::PlayerId player) {
        return std::any_of(snapshot.retreat_views().begin(), snapshot.retreat_views().end(), [&](const auto& view) {
            return view.player == player && view.state.phase == tt::RetreatPhase::idle && view.refusal == tt::RetreatRefusal::none;
        });
    };
    setup.campaign_retreat_order = [](tt::PlayerId player) {
        auto command = tt::retreat_command({0, player, 0}, tt::RetreatAction::start);
        return core::Result<script::authoritative::TacticalOrder>::success({player, std::move(command.units), std::move(command.payload)});
    };
    if (const auto refusal = space_entry_ai_module_refusal(impl_->ai_module_refusals, setup))
        return core::Result<script::foc::PreparedAiSession>::failure(*refusal);
    auto modules = skirmish::select_ai_modules(impl_->ai_modules, setup, true);
    if (!modules) return core::Result<script::foc::PreparedAiSession>::failure(modules.error());
    return script::foc::prepare_session(setup, modules.value());
}
SpaceEntryScriptServices space_entry_script_services(std::shared_ptr<const StockSpaceEntry> provider, GalacticParentQueryFactory parent_query,
    std::shared_ptr<script::foc::AiJournal> journal, std::function<std::shared_ptr<script::foc::CampaignGlobals>()> globals,
    StoryBattleHookProvider story) {
    struct State { GameSession::ChildConfigurator bind; };
    auto state = std::make_shared<State>();
    SpaceEntryScriptServices services;
    services.scripts = [provider = std::move(provider), state, parent_query = std::move(parent_query), journal = std::move(journal),
        globals = std::move(globals), story = std::move(story)](const ConflictRecord& record) {
        std::optional<GameSession::StoryBattleHooks> hooks;
        if (story) {
            auto asked = story(record);
            if (!asked) return core::Result<script::authoritative::ScriptScheduler>::failure(asked.error());
            hooks = std::move(asked).value();
        }
        auto prepared = provider->prepare_ai(record, parent_query ? parent_query(record) : GalacticParentQuery{}, journal,
            globals ? globals() : std::shared_ptr<script::foc::CampaignGlobals>{}, hooks ? &*hooks : nullptr);
        if (!prepared) return core::Result<script::authoritative::ScriptScheduler>::failure(prepared.error());
        state->bind = std::move(prepared.value().bind);
        return core::Result<script::authoritative::ScriptScheduler>::success(std::move(prepared.value().scripts));
    };
    services.bind = [state](script::authoritative::ScriptedTacticalSession& child) {
        if (!state->bind) return fail<void>("AI host was not prepared for this child");
        return state->bind(child);
    };
    return services;
}
namespace {
std::string digest_text(const std::array<std::uint8_t, 32>& digest) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    for (const auto byte : digest) { out += digits[byte >> 4U]; out += digits[byte & 15U]; }
    return out;
}
} // namespace
core::Result<battle::BattleStart> space_entry_presentation_start(
    const ConflictRecord& record, const skirmish::StartInputs& inputs) {
    // #12688: the refusal names what differs, so a player's log tells a wrong map from wrong unit tables.
    if (!record.tactical.skirmish || !inputs.tables)
        return fail<battle::BattleStart>("presentation scene identity differs: the record has no scene or the inputs no unit tables");
    if (record.tactical.skirmish->map != inputs.map)
        return fail<battle::BattleStart>("presentation scene identity differs: map '" + record.tactical.skirmish->map
            + "' recorded, '" + inputs.map + "' prepared");
    if (record.tactical.skirmish->map_sha256 != inputs.map_sha256)
        return fail<battle::BattleStart>("presentation scene identity differs: map hash " + record.tactical.skirmish->map_sha256
            + " recorded, " + inputs.map_sha256 + " prepared");
    if (const auto tables = skirmish::tables_identity(inputs); record.tactical.content_identity != tables)
        return fail<battle::BattleStart>("presentation scene identity differs: unit tables " + digest_text(record.tactical.content_identity)
            + " recorded, " + digest_text(tables) + " prepared");
    // Selected fleet-marker IDs are not saved. Copy actors; never rerun placement.
    battle::BattleStart start;
    start.map = record.tactical.skirmish->map;
    start.map_sha256 = record.tactical.skirmish->map_sha256;
    start.setup = record.tactical;
    start.match = record.tactical.skirmish->match;
    start.victory_condition = static_cast<tt::VictoryCondition>(record.tactical.skirmish->victory_condition);
    for (const auto& player : record.tactical.players) {
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const auto& row) { return battle::faction_id(row.name) == player.faction_id; });
        if (faction == inputs.factions.end()) return fail<battle::BattleStart>("unbound presentation faction");
        battle::StartPlayer visual;
        visual.player = player; visual.faction = faction->name;
        const auto slot = std::find_if(record.tactical.skirmish->slots.begin(), record.tactical.skirmish->slots.end(),
            [&](const auto& row) { return row.player == player.player_id; });
        visual.lobby = slot != record.tactical.skirmish->slots.end();
        visual.human = visual.lobby && slot->human;
        if (visual.lobby && !visual.human) visual.difficulty = slot->difficulty;
        start.players.push_back(std::move(visual));
    }
    auto names = skirmish::map_object_type_names(inputs.placements);
    for (const auto& type : inputs.tables->units) names.emplace(battle::type_id(type.id), type.id);
    // #8103: a unit the map placed keeps the record it stands for, so a viewer shows the unit and skips the map's own
    // static art for that record. The saved actors carry no record, so the pass pairs each unit that is not a force or
    // the station with a map-object placement of its type at the same spot (the layer adjust only moves the height).
    // WGT-121: suppress every consumed source, including misses. Never draw again on restore.
    for (const auto& p : inputs.placements) if (!p.map_load_spawns.empty())
        start.removed.push_back({p.record, p.type, p.owner_faction, battle::Removal::map_load_spawn});
    std::vector<bool> claimed(inputs.placements.size(), false);
    for (const auto& unit : record.tactical.units) {
        const auto name = names.find(unit.type_id);
        if (name == names.end()) return fail<battle::BattleStart>("unbound presentation actor type");
        battle::StartUnit visual;
        visual.state = unit; visual.type = name->second;
        const auto force = std::find_if(record.forces.begin(), record.forces.end(),
            [&](const auto& row) { return row.id == unit.entity_id; });
        visual.role = unit.entity_id == record.station ? battle::UnitRole::station
            : force != record.forces.end() ? battle::UnitRole::fleet : battle::UnitRole::free_unit;
        if (visual.role == battle::UnitRole::free_unit) {
            for (std::size_t at = 0; at < inputs.placements.size(); ++at) {
                const auto& placement = inputs.placements[at];
                // A placement without a position stands at the origin in the entry's own start (the Bespin and Mon Calamari missions place two such objects).
                const auto spot_x = placement.position ? placement.position->x : decltype(unit.position.x){};
                const auto spot_y = placement.position ? placement.position->y : decltype(unit.position.y){};
                if (claimed[at] || spot_x != unit.position.x || spot_y != unit.position.y) continue;
                if (placement.map_load_spawns.empty()) {
                    if (!skirmish::is_map_object_placement(placement) || battle::type_id(placement.type) != unit.type_id) continue;
                } else if (std::none_of(placement.map_load_spawns.begin(), placement.map_load_spawns.end(),
                        [&](const auto& choice) { return battle::type_id(choice.type) == unit.type_id; })) continue;
                claimed[at] = true;
                visual.record = placement.record;
                // The entry's own start gives every placed unit of a known type the placed role, a station-kind one too.
                visual.role = inputs.tables->find(visual.type) ? battle::UnitRole::placed : battle::UnitRole::map_object;
                break;
            }
        }
        if (const auto* type = inputs.tables->find(visual.type)) {
            if (type->kind == units::UnitKind::squadron && !type->members.empty()) {
                visual.craft = static_cast<std::uint32_t>(type->members.size());
                visual.craft_type = type->members.front().craft;
            }
            // Render-slot metadata only: the native child owns the actual launch schedule.
            if (type->spawner && unit.garrison_enabled) for (const auto& entry : type->spawner->starting) {
                battle::Launch launch;
                launch.spawner = unit.entity_id; launch.spawner_type = visual.type; launch.owner = unit.owner;
                launch.squadron = entry.squadron; launch.count = entry.count;
                launch.delay_seconds = type->spawner->delay_seconds;
                start.launches.push_back(std::move(launch));
            }
        }
        start.units.push_back(std::move(visual));
    }
    start.arrivals = battle::plan_start_arrivals(start, *inputs.tables);
    return core::Result<battle::BattleStart>::success(std::move(start));
}

core::Result<std::shared_ptr<const platform::PreparedCampaignBattle>> StockSpaceEntry::presentation(
    const ConflictRecord& record, const tt::TacticalContent& content) const {
    using Result = core::Result<std::shared_ptr<const platform::PreparedCampaignBattle>>;
    if (!record.tactical.skirmish) return fail<std::shared_ptr<const platform::PreparedCampaignBattle>>("unresolved presentation scene");
    const auto at = impl_->maps.find(record.tactical.skirmish->map);
    if (at == impl_->maps.end()) return fail<std::shared_ptr<const platform::PreparedCampaignBattle>>("presentation map was not prepared");
    std::optional<gc_profile::Scope> phase; // #9742: diagnostic counters only
    phase.emplace(gc_profile::Phase::pres_tables);
    std::array<std::uint8_t, 32> tables_digest{};
    units::UnitTables source_tables;
    if (const auto resolved = impl_->resolved_tables_for(record, *at->second.tables)) {
        // The entry just resolved: this closure and its identity (#9742). The hold ends with the first presentation.
        source_tables = resolved->tables; tables_digest = resolved->identity;
        const std::lock_guard lock(impl_->presentation_mutex);
        if (impl_->resolved_tables == resolved) impl_->resolved_tables.reset();
    } else {
        auto tables = impl_->record_tables(*at->second.tables, record, at->second.inputs.placements);
        if (!tables) return Result::failure(tables.error());
        tables_digest = units::content_identity(tables.value());
        source_tables = std::move(tables).value();
    }
    if (record.tactical.content_identity != tables_digest)
        return fail<std::shared_ptr<const platform::PreparedCampaignBattle>>("presentation content identity differs");
    phase.emplace(gc_profile::Phase::pres_copy);
    auto view = std::make_shared<platform::PreparedCampaignBattle>();
    view->setup = record.tactical; view->tables = std::move(source_tables);
    {
        const std::lock_guard lock(impl_->presentation_mutex);
        if (impl_->presentation_start && impl_->presentation_start->setup == record.tactical)
            view->start = impl_->presentation_start;
    }
    if (!view->start) {
        auto inputs = at->second.inputs; inputs.tables = &view->tables;
        skirmish::remember_tables_identity(inputs, tables_digest);
        auto start = space_entry_presentation_start(record, inputs);
        if (!start) return Result::failure(start.error());
        view->start = std::move(start).value();
    }
    view->content.load_notes = content.load_notes;
    // The types the debug set left out say so in the battle's notes the viewer publishes (EAWR-LOAD-0452).
    { const std::lock_guard lock(impl_->debug_types_mutex);
      view->content.load_notes.insert(view->content.load_notes.end(), impl_->debug_type_notes.begin(), impl_->debug_type_notes.end()); }
    view->content.sensors = content.sensors; view->content.durability = content.durability;
    view->content.motion = content.motion; view->content.combat = content.combat; view->content.abilities = content.abilities;
    view->content.fog = content.fog; view->content.map_box = content.map_box;
    view->victory = content.victory; view->economy = content.economy;
    for (const auto& declaration : impl_->briefings) if (declaration.player == record.invader || declaration.player == record.defender) {
        platform::PreparedCampaignBattle::Briefing briefing; briefing.player = declaration.player;
        briefing.content = declaration.player == record.invader ? declaration.attacker : declaration.defender;
        for (const auto& force : record.forces) if (!force.destroy_after_tactical && force.role != ForceRole::escort) {
            const auto* type = impl_->type(force.type);
            if (type && type->space_allowed) briefing.available_persistent_types.push_back(battle::type_id(type->tactical));
        }
        std::sort(briefing.available_persistent_types.begin(), briefing.available_persistent_types.end());
        briefing.available_persistent_types.erase(std::unique(briefing.available_persistent_types.begin(), briefing.available_persistent_types.end()), briefing.available_persistent_types.end());
        briefing.intro.local_attacker = declaration.player == record.invader;
        briefing.intro.conflict_lead = impl_->plan.solo_reference_human() == declaration.player;
        briefing.intro.network = std::count_if(impl_->plan.galaxy().seats.begin(), impl_->plan.galaxy().seats.end(), [](const auto& seat) { return seat.active && seat.kind == gc::SeatKind::human; }) > 1;
        // BA-72: a battle the story links (LINK_TACTICAL: a plot and no corruption mission) has no tactical intro speech; the
        // original clears the intro gate when the story launches it, so the line is skipped, not held for the cinematic.
        briefing.enabled = record.story_plot.empty() || record.corruption_mission;
        // Runtime cinematic settings/admission remain E's explicit gate inputs.
        view->briefings.push_back(std::move(briefing));
    }
    return Result::success(std::move(view));
}
} // namespace eawr::campaign
