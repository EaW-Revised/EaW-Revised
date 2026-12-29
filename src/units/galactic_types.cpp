#include "eawr/units/galactic_types.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/core/text.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"

#include <algorithm>
#include <set>
#include <cassert>
#include <limits>
#include <optional>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eawr::units {
namespace {

using Fixed = sim::math::Fixed;
using IssueKind = data::galactic::IssueKind;

bool equal(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

bool space(const char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view text) {
    return core::trim(text);
}

std::vector<std::string> names(const std::string_view text, const bool category_mask = false) {
    std::vector<std::string> result;
    std::string word;
    for (const char c : text) {
        if (space(c) || c == ',' || (category_mask && c == '|')) {
            if (!word.empty()) result.push_back(std::move(word));
            word.clear();
        } else word += c;
    }
    if (!word.empty()) result.push_back(std::move(word));
    return result;
}

std::vector<std::string> composition(data::retail::Layers layers, const std::string_view tag) {
    std::vector<std::string> result;
    for (auto remaining = layers.size(); remaining > 0; --remaining) {
        bool first = true;
        for (const auto& child : layers[remaining - 1]->root.children) {
            if (!equal(child.name, tag) || data::retail::is_placeholder(child.raw_text)) continue;
            const auto tokens = names(child.raw_text);
            if (tokens.empty()) continue;
            data::tag_trace::used(child);
            if (remaining != layers.size() && first) result.clear();
            first = false;
            result.insert(result.end(), tokens.begin(), tokens.end());
        }
    }
    return result;
}

// WGEP-21: the prerequisite list is a name-reference list too, so its occurrences add up as in composition(). The text keeps the
// '|' links: a '|' that starts an occurrence links to the name before it (RGC-09), one that ends an occurrence links nothing.
std::string prerequisite_text(data::retail::Layers layers) {
    std::string result;
    for (const auto* node : data::retail::list(layers, "Required_Special_Structures", data::retail::ListRule::replace_by_variant_all)) {
        if (!result.empty()) {
            while (!result.empty() && (space(result.back()) || result.back() == ',' || result.back() == '|')) result.pop_back();
            if (!result.empty()) result += ", ";
        }
        result += trim(node->raw_text);
    }
    return result;
}

std::vector<const data::XmlNode*> ability_blocks(data::retail::Layers layers) {
    std::vector<const data::XmlNode*> result;
    for (auto remaining = layers.size(); remaining > 0; --remaining) {
        for (const auto& child : layers[remaining - 1]->root.children) {
            if (!equal(child.name, "Abilities")) continue;
            // WAR-84: an authored variant block clears first, even if it has no abilities.
            if (remaining != layers.size()) result.clear();
            result.push_back(&child);
        }
    }
    for (const auto* node : result) data::tag_trace::used(node);
    return result;
}

template <typename T> struct Field { std::string_view tag; T GalacticType::*member; };

constexpr Field<std::optional<Fixed>> numbers[] = {
    {"Hyperspace_Speed", &GalacticType::hyperspace_speed}, {"Population_Value", &GalacticType::population_value},
    {"Political_Control", &GalacticType::political_control}, {"Cheap_Bribe_Cost", &GalacticType::cheap_bribe_cost},
    {"Expensive_Bribe_Cost", &GalacticType::expensive_bribe_cost}, {"Build_Cost_Credits", &GalacticType::build_cost_credits},
    {"Score_Cost_Credits", &GalacticType::score_cost_credits},
    {"Piracy_Value_Credits", &GalacticType::piracy_value_credits},
    {"Build_Time_Seconds", &GalacticType::build_time_seconds}, {"Maintenance_Cost", &GalacticType::maintenance_cost},
    {"AI_Combat_Power", &GalacticType::ai_combat_power}};
constexpr Field<std::optional<std::int64_t>> counts[] = {
    {"Build_Advances_Tech_Level", &GalacticType::build_advances_tech_level},
    {"Squadron_Capacity", &GalacticType::squadron_capacity}, {"Tech_Level", &GalacticType::tech_level},
    {"Required_Ground_Base_Level", &GalacticType::required_ground_base_level},
    {"Required_Star_Base_Level", &GalacticType::required_star_base_level}, {"Base_Level", &GalacticType::base_level},
    {"Additional_Population_Capacity", &GalacticType::additional_population_capacity},
    {"Build_Limit_Current_Per_Player", &GalacticType::build_limit_current_per_player},
    {"Build_Limit_Lifetime_Per_Player", &GalacticType::build_limit_lifetime_per_player}};
constexpr Field<std::optional<bool>> flags[] = {
    {"Is_Stealth_Company", &GalacticType::stealth_company},
    {"Can_Hyperspace_Without_Activating_Ability", &GalacticType::can_hyperspace_without_ability},
    {"Hyperspace", &GalacticType::hyperspace_capable},
    {"Always_Spawn_In_Orbit", &GalacticType::always_spawn_in_orbit},
    {"Stay_In_Transport_During_Ground_Battle", &GalacticType::stays_in_transport},
    {"Build_Initially_Locked", &GalacticType::build_initially_locked},
    {"Build_Requires_Initial_Placement", &GalacticType::build_requires_initial_placement},
    {"Build_Time_Reduced_By_Multiple_Factories", &GalacticType::build_time_reduced_by_multiple_factories},
    {"Is_Named_Hero", &GalacticType::named_hero}, {"Is_Super_Weapon_Killer", &GalacticType::superweapon_killer},
    {"Can_Participate_In_Space_Battle", &GalacticType::can_participate_in_space}};
constexpr Field<std::string> texts[] = {
    {"Is_Sellable", &GalacticType::sellable},
    {"Company_Transport_Unit", &GalacticType::company_transport},
    {"Create_Additional_Object", &GalacticType::additional_creation_type},
    {"Next_Level_Base", &GalacticType::next_level_base}, {"Political_Faction", &GalacticType::political_faction},
    {"Required_Special_Structures", &GalacticType::required_special_structures},
    {"Unique_Space_Unit", &GalacticType::unique_space_unit}, {"Unique_Ground_Unit", &GalacticType::unique_ground_unit},
    {"Land_Bomber_Type", &GalacticType::land_bomber_type}};
// The original's name-reference lists: every occurrence counts (WGEP-21/23, merged as WAR-84). Encoded before `lists`.
constexpr Field<std::vector<std::string>> reference_lists[] = {
    {"Required_Orbiting_Units", &GalacticType::required_orbiting_units}, {"Required_Planets", &GalacticType::required_planets}};
constexpr Field<std::vector<std::string>> lists[] = {
    {"Affiliation", &GalacticType::affiliation},
    {"CategoryMask", &GalacticType::category_mask}, {"SpaceBehavior", &GalacticType::space_behavior},
    {"LandBehavior", &GalacticType::land_behavior}, {"Behavior", &GalacticType::behavior}};

void issue(GalacticTypeTable& table, const GalacticType& type, const data::XmlNode& node,
    const IssueKind kind, const std::string_view reason) {
    table.issues.push_back({kind, node.source.logical_path, node.source.line, type.name, node.name,
        trim(node.raw_text), std::string(reason)});
}

std::optional<Fixed> number(GalacticTypeTable& table, const GalacticType& type, const data::XmlNode& node) {
    const auto value = data::retail::float_value(node.raw_text);
    if (!value) {
        issue(table, type, node, IssueKind::bad_value, "not a number in Q24 range");
        return std::nullopt;
    }
    if (!value->exact) issue(table, type, node, IssueKind::trailing_text, "read as its leading number (AU-82)");
    return value->value;
}

// An integer-typed tag (LSA-P1): the leading digits, a fraction dropped, text 0, saturated at 32 bits.
std::optional<std::int64_t> whole_number(GalacticTypeTable& table, const GalacticType& type, const data::XmlNode& node) {
    const auto value = data::retail::integer_value(node.raw_text);
    if (!value) {
        issue(table, type, node, IssueKind::bad_value, "expected an integer");
        return std::nullopt;
    }
    if (!value->exact) issue(table, type, node, IssueKind::trailing_text, "read as its leading integer (LSA-P1)");
    return value->value;
}

class Encoder {
public:
    void byte(const std::uint8_t value) { bytes.push_back(value); }
    void integer(const std::int64_t value) {
        const auto bits = static_cast<std::uint64_t>(value);
        for (unsigned shift = 0; shift < 64; shift += 8) byte(static_cast<std::uint8_t>(bits >> shift));
    }
    void text(const std::string_view value) { integer(static_cast<std::int64_t>(value.size())); for (const char c : value) byte(static_cast<std::uint8_t>(c)); }
    void encode(const std::optional<Fixed>& value) { byte(value ? 1 : 0); if (value) integer(value->raw()); }
    void encode(const std::optional<std::int64_t>& value) { byte(value ? 1 : 0); if (value) integer(*value); }
    void encode(const std::optional<bool>& value) { byte(!value ? 0 : (*value ? 2 : 1)); }
    void encode(const std::string& value) { text(value); }
    void encode(const std::vector<std::string>& value) { integer(static_cast<std::int64_t>(value.size())); for (const auto& item : value) text(item); }
    template <typename T, std::size_t N> void fields(const GalacticType& type, const Field<T> (&descriptors)[N]) {
        for (const auto& field : descriptors) encode(type.*field.member);
    }
    std::vector<std::uint8_t> bytes;
};

// #8161, WGEP-158: the original's type-load fixup (debug build, confirmed by a retail capture of Republic at War: a company
// authoring Required_Ground_Base_Level 0 is built on the ground tab). A type that is not a base (Base_Level 0), is buildable
// (cost above 0, or -1), is not a named hero (Is_Named_Hero) and does not behave like DUMMY_GROUND_STRUCTURE reads an authored 0 on
// BOTH required levels as ground level 1; when both levels are nonzero the starbase level is cleared. Every reader of the table
// (production admission, the build bar's domain, the AI's channel) therefore sees the effective level.
void apply_build_level_fixup(GalacticType& type) noexcept {
    if (type.base_level.value_or(0) != 0 || type.named_hero.value_or(false)) return;
    const auto cost = type.build_cost_credits.value_or(Fixed{}).raw();
    if (cost <= 0 && cost != -Fixed::scale) return;
    if (std::any_of(type.behavior.begin(), type.behavior.end(), [](const auto& role) { return equal(role, "DUMMY_GROUND_STRUCTURE"); }))
        return;
    if (type.required_ground_base_level.value_or(0) == 0 && type.required_star_base_level.value_or(0) == 0)
        type.required_ground_base_level = 1;
    if (type.required_ground_base_level.value_or(0) != 0 && type.required_star_base_level.value_or(0) != 0)
        type.required_star_base_level = 0;
}

} // namespace

bool built_on_ground(const GalacticType& type) noexcept {
    return type.build_cost_credits.value_or(Fixed{}).raw() >= Fixed::scale
        && (type.required_ground_base_level.value_or(0) != 0
            || std::any_of(type.behavior.begin(), type.behavior.end(), [](const auto& role) {
                return equal(role, "DUMMY_GROUND_STRUCTURE");
            }));
}

bool destroy_raises_story_notice(const GalacticType& type) noexcept {
    const auto selectable = [](const std::vector<std::string>& roles) {
        return std::any_of(roles.begin(), roles.end(), [](const auto& role) { return equal(role, "SELECTABLE"); });
    };
    return type.named_hero.value_or(false) || type.generic_hero.value_or(false) || selectable(type.behavior)
        || selectable(type.galactic_behavior);
}

struct GalacticTypeTable::NameIndex {
    std::unordered_map<std::string, std::size_t, NameHash, NameEqual> first;
    std::size_t count{};
    // The bad-value issues of each owner, in list order, among the first `issues` rows: resolving a type asks for its own
    // rows only. Issues are only appended to a table, so rows past `issues` are still scanned.
    std::unordered_map<std::string, std::vector<std::size_t>, NameHash, NameEqual> bad_values;
    std::size_t issues{};
};

void GalacticTypeTable::rebuild_name_index() {
    auto index = std::make_shared<NameIndex>();
    index->count = types.size();
    index->first.reserve(types.size());
    for (std::size_t i = 0; i < types.size(); ++i) index->first.try_emplace(types[i].name, i);
    index->issues = issues.size();
    for (std::size_t i = 0; i < issues.size(); ++i)
        if (issues[i].kind == IssueKind::bad_value) index->bad_values[issues[i].owner].push_back(i);
    names = std::move(index);
}

const GalacticType* GalacticTypeTable::find(const std::string_view name) const noexcept {
    if (names && names->count == types.size()) {
        const auto at = names->first.find(name);
        if (at != names->first.end() && equal(types[at->second].name, name)) {
            assert(std::none_of(types.begin(), types.begin() + static_cast<std::ptrdiff_t>(at->second),
                [&](const auto& earlier) { return equal(earlier.name, name); }));
            return &types[at->second];
        }
    }
    for (const auto& type : types) if (equal(type.name, name)) return &type;
    return nullptr;
}
bool builds_hero(const GalacticTypeTable& table, const std::string_view name) noexcept {
    const auto* type = table.find(name);
    if (!type) return false;
    const auto first = [&](const std::vector<std::string>& members) -> const GalacticType* {
        for (const auto& member : members) if (const auto* found = table.find(member)) return found;
        return nullptr;
    };
    const auto* built = first(type->company_units);
    if (!built) built = first(type->squadron_units);
    if (!built) built = type;
    return built->named_hero.value_or(false) || built->special_weapon_in_space.value_or(false);
}
core::Result<GalacticType> resolve_initial_galactic_type(const GalacticTypeTable& table,
    const std::string_view name) {
    const auto* original = table.find(name);
    const auto fail = [&](const std::string& message) {
        core::Diagnostic error; error.code = "EAWR-SIM-0501"; error.message = std::string(name) + ": " + message;
        if (original) { error.logical_path = original->file; error.line = original->line; }
        return core::Result<GalacticType>::failure(std::move(error));
    };
    if (!original) return fail("missing original galactic type");
    const auto unusable = [&](const data::galactic::Issue& issue) {
        return issue.kind == IssueKind::bad_value && equal(issue.owner, original->name)
        && ((!original->hyperspace_speed && issue.tag == "Hyperspace_Speed")
            || (!original->political_control && issue.tag == "Political_Control")
            || (!original->squadron_capacity && issue.tag == "Squadron_Capacity")
            || (!original->build_cost_credits && issue.tag == "Build_Cost_Credits")
            || (!original->maintenance_cost && issue.tag == "Maintenance_Cost")
            || (!original->build_time_seconds && issue.tag == "Build_Time_Seconds")
            || (!original->maintenance_cost && issue.tag == "Maintenance_Cost")
            || (!original->build_advances_tech_level && issue.tag == "Build_Advances_Tech_Level")
            || (!original->ai_combat_power && issue.tag == "AI_Combat_Power"));
    };
    const data::galactic::Issue* refused = nullptr;
    std::size_t scan_from = 0;
    if (table.names && table.names->issues <= table.issues.size()) {
        scan_from = table.names->issues;
        if (const auto own = table.names->bad_values.find(original->name); own != table.names->bad_values.end())
            for (const auto row : own->second) if (unusable(table.issues[row])) { refused = &table.issues[row]; break; }
    }
    for (std::size_t row = scan_from; !refused && row < table.issues.size(); ++row)
        if (unusable(table.issues[row])) refused = &table.issues[row];
    if (refused) return fail("invalid authored " + refused->tag + " cannot use an omission default");
    auto type = *original;
    if (type.squadron_capacity && (*type.squadron_capacity < 0
            || static_cast<std::uint64_t>(*type.squadron_capacity) > std::numeric_limits<std::uint32_t>::max()))
        return fail("unbounded squadron capacity");
    // WGA-507: a squadron type takes the slowest hyperspace speed among its member craft, whatever it authors itself (the
    // original sets this at data load). Members outside the table or without a speed do not count; with no counted member the
    // type keeps its own value.
    if (!type.squadron_units.empty()) {
        std::optional<Fixed> slowest;
        for (const auto& member_name : type.squadron_units) {
            const auto* member = table.find(member_name);
            if (member && member->hyperspace_speed && (!slowest || *member->hyperspace_speed < *slowest))
                slowest = member->hyperspace_speed;
        }
        if (slowest) type.hyperspace_speed = slowest;
    }
    if (!type.hyperspace_speed) type.hyperspace_speed = Fixed{};
    if (!type.political_control) type.political_control = Fixed{};
    if (!type.squadron_capacity) type.squadron_capacity = 0;
    if (!type.hyperspace_capable) type.hyperspace_capable = false;
    if (!type.always_spawn_in_orbit) type.always_spawn_in_orbit = false;
    // WGM-100/WGEP-92 omission defaults belong to movement and production
    // consumers. Retain authored absence in content-bearing original facts.
    if (type.build_advances_tech_level && (*type.build_advances_tech_level < 0
            || static_cast<std::uint64_t>(*type.build_advances_tech_level) > std::numeric_limits<std::uint32_t>::max()))
        return fail("invalid unsigned technology target");
    return core::Result<GalacticType>::success(std::move(type));
}

namespace {

// What one object definition gives every table: a function of the catalog alone. Which rows a table takes, and everything
// that looks at other rows (references, container strength), is decided per table in assemble_type_table.
struct TypeRow {
    GalacticType type;
    std::vector<data::galactic::Issue> issues;       // found while reading: listed even when the row is left out
    std::vector<data::galactic::Issue> unknown_tags; // listed only with the row
    bool resolved{};
    bool relevant{}; // carries a galactic tag the table tracks
};

TypeRow read_type_row(const data::Catalog& catalog, const data::Definition& definition) {
    TypeRow row;
    GalacticTypeTable table; // collects this row's issues only
    GalacticType& type = row.type;
    type.name = definition.id;
    type.object_class = definition.type_name;
    type.file = definition.root.source.logical_path;
    type.line = definition.root.source.line;
    const auto members = catalog.member_flags(definition.id);
    if (members) {
        type.ground_company_member = members.value().ground_company_member;
        type.squadron_member = members.value().squadron_member;
    } else {
        table.issues.push_back({IssueKind::bad_value, type.file, type.line,
            type.name, "member-parse-timeline", {}, members.error().message});
    }
    std::vector<const data::Definition*> layers;
    const auto resolved = catalog.resolve_shared(definition.id, data::Category::game_object);
    if (resolved) {
        for (const auto& name : resolved.value()->chain) {
            if (const auto* layer = catalog.find(name, data::Category::game_object)) layers.push_back(layer);
        }
    } else {
        table.issues.push_back({IssueKind::dangling_reference, definition.root.source.logical_path,
            definition.root.source.line, type.name, "Variant_Of_Existing_Type", {}, resolved.error().message});
        // CGS-13: the debug build overlays nothing when the base is absent, so the object holds only its own
        // tags; the catalog cannot resolve such a chain, so the type stays out of the table (reported above).
        row.issues = std::move(table.issues);
        return row;
    }
    if (layers.empty()) layers.push_back(&definition);
    bool relevant = type.ground_company_member == true || type.squadron_member == true;
    const auto node = [&](const std::string_view tag) {
        const auto* found = data::retail::single(layers, tag);
        relevant = relevant || found != nullptr;
        return found;
    };
    for (const auto& field : numbers) if (const auto* at = node(field.tag)) {
        // LSA-15/16: these fields use integer parsing, despite their fixed-point consumers.
        if (field.tag == "Build_Cost_Credits" || field.tag == "Build_Time_Seconds") {
            const auto parsed = data::retail::integer_value(at->raw_text);
            if (parsed) {
                const auto value = field.tag == "Build_Time_Seconds"
                    ? static_cast<std::int64_t>(static_cast<std::uint32_t>(parsed->value))
                    : static_cast<std::int64_t>(parsed->value);
                type.*field.member = Fixed::from_integer(value).value();
            }
        } else type.*field.member = number(table, type, *at);
    }
    if (const auto* at = node("Space_Override_Population_Value"))
        type.space_override_population_value = number(table, type, *at);
    for (const auto& field : counts) {
        const auto* at = node(field.tag);
        if (!at) continue;
        const auto parsed = data::retail::integer_value(at->raw_text);
        if (!parsed) continue;
        if (!parsed->exact) issue(table, type, *at, IssueKind::trailing_text, "read as a saturated leading integer (LSA-P1)");
        // LSA-P2: these two fields retain the unsigned interpretation of the atoi bits.
        type.*field.member = field.tag == "Squadron_Capacity" || field.tag == "Build_Advances_Tech_Level"
            ? static_cast<std::int64_t>(static_cast<std::uint32_t>(parsed->value)) : parsed->value;
    }
    for (const auto& field : flags) if (const auto* at = node(field.tag)) type.*field.member = data::retail::boolean(at->raw_text);
    for (const auto& field : texts) if (const auto* at = node(field.tag)) type.*field.member = trim(at->raw_text);
    if (node("Required_Special_Structures")) type.required_special_structures = prerequisite_text(layers);
    for (const auto& field : reference_lists) if (node(field.tag)) type.*field.member = composition(layers, field.tag);
    for (const auto& field : lists) if (const auto* at = node(field.tag))
        type.*field.member = names(at->raw_text, field.tag == "CategoryMask");
    // WST-34, WTA-36: not through node(), so that none of these tags alone adds a type to the table.
    if (const auto* at = data::retail::single(layers, "Is_Generic_Hero")) type.generic_hero = data::retail::boolean(at->raw_text);
    if (const auto* at = data::retail::single(layers, "Is_Special_Weapon_In_Space")) type.special_weapon_in_space = data::retail::boolean(at->raw_text); // WTA-36
    if (const auto* at = data::retail::single(layers, "GalacticBehavior")) type.galactic_behavior = names(at->raw_text);
    // WAR-84: the first nonempty variant occurrence clears inherited members.
    for (const auto& [tag, destination] : {std::pair{"Squadron_Units", &type.squadron_units},
             std::pair{"Company_Units", &type.company_units}}) {
        *destination = composition(layers, tag);
        relevant = relevant || !destination->empty();
    }
    for (std::size_t tech = 0; tech < type.starting_spawned_units.size(); ++tech) {
        const auto tag = "Starting_Spawned_Units_Tech_" + std::to_string(tech);
        for (const auto* at : data::retail::list(layers, tag, data::retail::ListRule::append)) {
            relevant = true;
            const auto row = names(at->raw_text);
            if (row.size() < 2) {
                issue(table, type, *at, IssueKind::bad_value, "expected spawned type and count");
                continue;
            }
            // LSA-05: placeholders skip a whole key, not the numeric token of a pair.
            const auto parsed_count = data::retail::integer_value(row[1]);
            if (row.size() > 2 || !parsed_count || !parsed_count->exact)
                issue(table, type, *at, IssueKind::trailing_text, "read the first type/count pair (AU-82)");
            type.starting_spawned_units[tech].push_back({row[0], data::retail::integer_constant(row[1])});
        }
    }
    for (const auto* abilities : ability_blocks(layers)) {
        for (const auto& ability : abilities->children) {
            if (equal(ability.name, "Political_Control_Protection_Ability")
                || equal(ability.name, "Political_Transition_Bonus_Ability")) {
                relevant = true;
                GalacticControlAbility initial;
                initial.protection = equal(ability.name, "Political_Control_Protection_Ability");
                data::tag_trace::used_attribute(ability, "Name");
                for (const auto& attribute : ability.attributes)
                    if (equal(attribute.name, "Name")) initial.name = attribute.value;
                for (const auto& child : ability.children) {
                    if (data::retail::is_placeholder(child.raw_text)) continue;
                    if (equal(child.name, "Initially_Enabled")) {
                        data::tag_trace::used(child);
                        initial.initially_enabled = data::retail::boolean(child.raw_text);
                        if (!initial.initially_enabled) table.issues.push_back({IssueKind::bad_value, child.source.logical_path,
                            child.source.line, type.name, "Abilities/" + ability.name + "/Initially_Enabled",
                            trim(child.raw_text), "invalid automatic control enabled flag"});
                    } else if (equal(child.name, "Activation_Style")) {
                        data::tag_trace::used(child); initial.activation_style = trim(child.raw_text);
                    } else if (!initial.protection && equal(child.name, "Time_Reduction_Percentage")) {
                        data::tag_trace::used(child); initial.multiplier = number(table, type, child);
                    } else if (!initial.protection && equal(child.name, "Stacking_Category")) {
                        data::tag_trace::used(child);
                        initial.category = whole_number(table, type, child); // LSA-22
                    }
                }
                type.control_abilities.push_back(std::move(initial));
            }
            if (equal(ability.name, "Galactic_Stealth_Ability")) {
                relevant = true; GalacticInitialStealth initial;
                for (const auto& child : ability.children) {
                    if (data::retail::is_placeholder(child.raw_text)) continue;
                    if (equal(child.name, "Initially_Enabled")) {
                        data::tag_trace::used(child); initial.initially_enabled = data::retail::boolean(child.raw_text);
                        if (!initial.initially_enabled) table.issues.push_back({IssueKind::bad_value, child.source.logical_path,
                            child.source.line, type.name, "Abilities/Galactic_Stealth_Ability/Initially_Enabled",
                            trim(child.raw_text), "invalid initial stealth enabled flag"});
                    } else if (equal(child.name, "Activation_Style")) {
                        data::tag_trace::used(child); initial.activation_style = trim(child.raw_text);
                    } else if (equal(child.name, "Evade_Detection_Chance")) {
                        data::tag_trace::used(child); initial.evade_chance = number(table, type, child);
                    }
                }
                type.initial_stealth.push_back(std::move(initial));
            }
            if (!equal(ability.name, "Combat_Bonus_Ability") && !equal(ability.name, "Enhance_Defense_Ability")) continue;
            relevant = true;
            GalacticStrengthBonus bonus;
            bonus.defense = equal(ability.name, "Enhance_Defense_Ability");
            for (const auto& child : ability.children) {
                if (data::retail::is_placeholder(child.raw_text)) continue;
                if (equal(child.name, "Unit_Strength_Category") || equal(child.name, "Health_Bonus_Percentage")
                    || equal(child.name, "Damage_Bonus_Percentage") || equal(child.name, "Enhancement_Percentage"))
                    data::tag_trace::used(child);
                if (equal(child.name, "Unit_Strength_Category")) bonus.categories = names(child.raw_text, true);
                else if (equal(child.name, "Health_Bonus_Percentage")) bonus.health = number(table, type, child);
                else if (equal(child.name, "Damage_Bonus_Percentage")) bonus.damage = number(table, type, child);
                else if (equal(child.name, "Enhancement_Percentage")) bonus.enhancement = number(table, type, child);
            }
            type.strength_bonuses.push_back(std::move(bonus));
        }
    }
    row.resolved = true;
    row.relevant = relevant;
    row.issues = std::move(table.issues);
    table.issues.clear();
    for (const auto& child : definition.root.children) {
        if (child.schema_status == data::SchemaStatus::unknown) issue(table, type, child, IssueKind::unknown_tag, "the tag is not known for this class");
    }
    row.unknown_tags = std::move(table.issues);
    apply_build_level_fixup(type);
    return row;
}

// The rows of one catalog, in definition order. A resolved object without a tracked tag and without issues is not stored:
// only a table that names it needs its row, and reads it then.
struct KeptTypeRows {
    static constexpr std::uint32_t not_kept = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t catalog{};
    std::vector<std::uint32_t> slots; // by definition position
    std::vector<TypeRow> rows;
};

// The rows of the last catalog, keyed by Catalog::generation() (new for every load and overlay), never by an address.
// `read`: read them when they are not there yet; otherwise null.
std::shared_ptr<const KeptTypeRows> kept_type_rows(const data::Catalog& catalog, const bool read) {
    static std::mutex mutex;
    static std::shared_ptr<const KeptTypeRows> last;
    const auto generation = catalog.generation();
    if (generation == 0) return nullptr;
    // Held across the read: a second asker of the same catalog waits for this one instead of reading it again.
    const std::lock_guard lock(mutex);
    if (last && last->catalog == generation) return last;
    if (!read) return nullptr;
    auto kept = std::make_shared<KeptTypeRows>();
    kept->catalog = generation;
    for (const auto& definition : catalog.definitions()) {
        kept->slots.push_back(KeptTypeRows::not_kept);
        if (definition.category != data::Category::game_object || !definition.active || !definition.namespace_winner) continue;
        auto row = read_type_row(catalog, definition);
        if (row.resolved && !row.relevant && row.issues.empty()) continue;
        kept->slots.back() = static_cast<std::uint32_t>(kept->rows.size());
        kept->rows.push_back(std::move(row));
    }
    kept->rows.shrink_to_fit();
    last = std::move(kept);
    return last;
}

GalacticTypeTable assemble_type_table(const data::Catalog& catalog, const KeptTypeRows* kept, const bool include_planets,
    const std::span<const std::string> always_include, const bool only_included) {
    GalacticTypeTable table;
    const auto folded = [](const std::string_view text) {
        std::string result(text);
        for (char& c : result)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return result;
    };
    std::set<std::string> wanted;
    if (only_included) for (const auto& name : always_include) wanted.insert(folded(name));
    for (const auto& note : catalog.member_roster_notes())
        table.issues.push_back({IssueKind::dangling_reference, note.logical_path, note.line, note.owner, note.tag, {},
            note.tag + " slot " + std::to_string(note.slot) + " names " + note.name + ", which resolves to no object; the slot is skipped"});
    std::size_t next = 0;
    for (const auto& definition : catalog.definitions()) {
        const auto position = next++;
        if (definition.category != data::Category::game_object || !definition.active || !definition.namespace_winner
            || (!include_planets && equal(definition.type_name, "Planet"))) continue;
        if (only_included && !wanted.contains(folded(definition.id))) continue;
        const auto named = [&] {
            return std::any_of(always_include.begin(), always_include.end(),
                [&](const std::string& name) { return equal(name, definition.id); });
        };
        const auto slot = kept ? kept->slots[position] : KeptTypeRows::not_kept;
        std::optional<TypeRow> own;
        if (slot == KeptTypeRows::not_kept) {
            if (kept && !named()) continue; // no tracked tag, no issue
            own = read_type_row(catalog, definition);
        }
        const TypeRow& row = own ? *own : kept->rows[slot];
        table.issues.insert(table.issues.end(), row.issues.begin(), row.issues.end());
        if (!row.resolved || (!row.relevant && !named())) continue;
        table.issues.insert(table.issues.end(), row.unknown_tags.begin(), row.unknown_tags.end());
        if (own) table.types.push_back(std::move(own->type));
        else table.types.push_back(row.type);
    }
    table.rebuild_name_index();
    // Validate references without constructing any tactical types or hard-coding faction names.
    for (auto& type : table.types) {
        const auto reference = [&](const std::string_view tag, const std::string& name, const data::Category category) {
            if (name.empty() || catalog.find(name, category)) return;
            table.issues.push_back({IssueKind::dangling_reference, type.file, type.line, type.name, std::string(tag), name, "unresolved type or faction"});
        };
        reference("Next_Level_Base", type.next_level_base, data::Category::game_object);
        reference("Company_Transport_Unit", type.company_transport, data::Category::game_object);
        reference("Create_Additional_Object", type.additional_creation_type, data::Category::game_object);
        reference("Political_Faction", type.political_faction, data::Category::faction);
        for (auto* name : {&type.unique_space_unit, &type.unique_ground_unit, &type.land_bomber_type})
            if (equal(*name, "None")) name->clear(); // WAR-83: an explicit null reference
        reference("Unique_Space_Unit", type.unique_space_unit, data::Category::game_object);
        reference("Unique_Ground_Unit", type.unique_ground_unit, data::Category::game_object);
        reference("Land_Bomber_Type", type.land_bomber_type, data::Category::game_object);
        for (auto* name : {&type.unique_space_unit, &type.unique_ground_unit, &type.land_bomber_type})
            if (!name->empty() && !catalog.find(*name, data::Category::game_object)) name->clear(); // WAR-83: unresolved stays null
        for (std::size_t tech = 0; tech < type.starting_spawned_units.size(); ++tech)
            for (const auto& entry : type.starting_spawned_units[tech])
                reference("Starting_Spawned_Units_Tech_" + std::to_string(tech), entry.type, data::Category::game_object);
        for (const auto& name : type.affiliation) reference("Affiliation", name, data::Category::faction);
        for (const auto& [tag, values] : {std::pair{"Required_Orbiting_Units", &type.required_orbiting_units},
                 std::pair{"Required_Planets", &type.required_planets}, std::pair{"Squadron_Units", &type.squadron_units},
                 std::pair{"Company_Units", &type.company_units}}) {
            for (const auto& name : *values) reference(tag, name, data::Category::game_object);
        }
    }
    // WAR-82: company and then squadron post-load strength replace the containing
    // type's authored power/mask. Resolve dependencies first without storage-order effects.
    std::vector<std::uint8_t> ready(table.types.size());
    const auto binding_issue = [&](const GalacticType& type, const std::string_view tag, const std::string_view reason) {
        table.issues.push_back({IssueKind::bad_value, type.file, type.line, type.name, std::string(tag), {}, std::string(reason)});
    };
    std::function<bool(std::size_t)> bind = [&](const std::size_t index) {
        auto& type = table.types[index];
        if (ready[index] == 2) return true;
        if (ready[index] == 1) { binding_issue(type, "Company_Units", "cyclic container strength dependency"); return false; }
        ready[index] = 1;
        bool valid = true;
        for (const auto* members : {&type.company_units, &type.squadron_units}) {
            if (members->empty()) continue;
            Fixed power;
            std::vector<std::string> categories;
            for (const auto& name : *members) {
                const auto* member = table.find(name);
                if (!member) { valid = false; continue; }
                const auto member_index = static_cast<std::size_t>(member - table.types.data());
                if (!bind(member_index)) { valid = false; continue; }
                const auto sum = sim::math::add(power, member->ai_combat_power.value_or(Fixed{}));
                if (!sum) { binding_issue(type, "AI_Combat_Power", "container power overflows Q24"); valid = false; continue; }
                power = sum.value();
                for (const auto& category : member->category_mask)
                    if (std::none_of(categories.begin(), categories.end(), [&](const auto& value) { return equal(value, category); }))
                        categories.push_back(category);
            }
            type.ai_combat_power = valid ? std::optional<Fixed>{power} : std::nullopt;
            type.category_mask = std::move(categories);
            // WR-85: squadron post-load capability is the last authored craft's
            // resolved value, replacing even an explicit squadron Hyperspace tag.
            if (valid && members == &type.squadron_units)
                type.hyperspace_capable = table.find(members->back())->hyperspace_capable.value_or(false);
        }
        ready[index] = 2;
        return valid;
    };
    for (std::size_t index = 0; index < table.types.size(); ++index) static_cast<void>(bind(index));
    table.rebuild_name_index(); // again: the reference and strength passes added issues
    return table;
}

} // namespace

GalacticTypeTable galactic_type_table(const data::Catalog& catalog, const bool include_planets,
    const std::span<const std::string> always_include, const bool only_included) {
    // A recording tag trace needs the reads themselves. A table of a few names never reads the whole catalog for them.
    const auto kept = data::tag_trace::enabled() ? nullptr : kept_type_rows(catalog, !only_included);
    return assemble_type_table(catalog, kept.get(), include_planets, always_include, only_included);
}

GalacticTypeTable read_galactic_type_table(const data::Catalog& catalog, const bool include_planets,
    const std::span<const std::string> always_include, const bool only_included) {
    return assemble_type_table(catalog, nullptr, include_planets, always_include, only_included);
}

std::array<std::uint8_t, 32> galactic_content_identity(const GalacticTypeTable& table) {
    Encoder out;
    out.text("eawr-galactic-types-v6");
    out.integer(static_cast<std::int64_t>(table.types.size()));
    for (const auto& type : table.types) {
        out.text(type.name);
        out.text(type.object_class);
        out.fields(type, numbers);
        out.fields(type, counts);
        out.fields(type, flags);
        out.fields(type, texts);
        out.fields(type, reference_lists);
        out.fields(type, lists);
        out.encode(type.squadron_units);
        out.encode(type.company_units);
        out.encode(type.ground_company_member);
        out.encode(type.squadron_member);
        for (const auto& row : type.starting_spawned_units) {
            out.integer(static_cast<std::int64_t>(row.size()));
            for (const auto& entry : row) { out.text(entry.type); out.integer(entry.count); }
        }
        out.integer(static_cast<std::int64_t>(type.strength_bonuses.size()));
        for (const auto& bonus : type.strength_bonuses) {
            out.encode(bonus.categories); out.encode(bonus.health); out.encode(bonus.damage);
            out.encode(bonus.enhancement); out.byte(bonus.defense ? 1 : 0);
        }
        // Authored stealth contributes a nonempty extension in this domain.
        if (!type.control_abilities.empty()) {
            out.text("automatic-control-v1");
            out.integer(static_cast<std::int64_t>(type.control_abilities.size()));
            for (const auto& ability : type.control_abilities) {
                out.text(ability.name); out.byte(ability.protection ? 1 : 0);
                out.encode(ability.initially_enabled); out.text(ability.activation_style);
                out.encode(ability.multiplier); out.encode(ability.category);
            }
        }
        if (!type.initial_stealth.empty()) {
            out.integer(static_cast<std::int64_t>(type.initial_stealth.size()));
            for (const auto& ability : type.initial_stealth) {
                out.encode(ability.initially_enabled); out.text(ability.activation_style);
                out.encode(ability.evade_chance);
            }
        }
        if (type.space_override_population_value) {
            out.text("space-population-override-v1");
            out.encode(type.space_override_population_value);
        }
    }
    return core::sha256(std::span<const std::uint8_t>(out.bytes));
}

GalacticEconomicTable galactic_economic_table(const data::Catalog& catalog) {
    GalacticEconomicTable result;
    for (const auto& definition : catalog.definitions()) {
        if (definition.category != data::Category::game_object || !definition.active || !definition.namespace_winner) continue;
        std::vector<const data::Definition*> layers;
        const auto resolved = catalog.resolve_shared(definition.id, data::Category::game_object);
        if (resolved) for (const auto& name : resolved.value()->chain)
            if (const auto* at = catalog.find(name, data::Category::game_object)) layers.push_back(at);
        if (layers.empty()) layers.push_back(&definition);
        GalacticEconomicType type; type.name = definition.id; type.object_class = definition.type_name;
        // WGUI-19/25: authored spies also belong to unit actors, including ground-activated scouts.
        type.system_spies = data::galactic::system_spy_definitions(catalog, definition, result.issues);
        type.mining_colony = false; // WGS-90.
        GalacticType context; context.name = type.name;
        GalacticTypeTable diagnostics;
        // WGEP-166/168: effective ability blocks and authored source names. A repeated
        // name replaces its source's percentage rather than adding another modifier.
        for (const auto* block : ability_blocks(layers)) for (const auto& ability : block->children) {
            if (!equal(ability.name, "Reduce_Technology_Price_Ability")) continue;
            GalacticTechnologyPriceAbility technology;
            data::tag_trace::used_attribute(ability, "Name");
            for (const auto& attribute : ability.attributes)
                if (equal(attribute.name, "Name")) technology.name = attribute.value;
            for (const auto& child : ability.children) {
                if (data::retail::is_placeholder(child.raw_text)) continue;
                if (equal(child.name, "Initially_Enabled")) {
                    data::tag_trace::used(child);
                    technology.initially_enabled = data::retail::boolean(child.raw_text);
                    if (!technology.initially_enabled) issue(diagnostics, context, child, IssueKind::bad_value, "expected technology reduction enabled flag");
                } else if (equal(child.name, "Activation_Style")) {
                    data::tag_trace::used(child); technology.activation_style = trim(child.raw_text);
                } else if (equal(child.name, "Price_Reduction_Percentage") && !data::retail::is_placeholder(child.raw_text)) {
                    data::tag_trace::used(child); technology.reduction = number(diagnostics, context, child);
                }
            }
            const auto previous = std::find_if(type.technology_prices.begin(), type.technology_prices.end(),
                [&](const auto& row) { return row.name == technology.name; });
            if (previous == type.technology_prices.end()) type.technology_prices.push_back(std::move(technology));
            else *previous = std::move(technology);
        }
        if (const auto* at = data::retail::single(layers, "Planet_Is_Mining_Colony")) {
            type.mining_colony = data::retail::boolean(at->raw_text);
            if (!type.mining_colony) issue(diagnostics, context, *at, IssueKind::bad_value, "expected authored mining colony flag");
        }
        for (const auto* block : ability_blocks(layers)) for (const auto& ability : block->children) {
            const bool mine = equal(ability.name, "Planet_Income_Bonus_Ability");
            const bool gamble = equal(ability.name, "Planet_Income_Gambling_Ability");
            const bool price = equal(ability.name, "Reduce_Production_Price_Ability");
            const bool time = equal(ability.name, "Reduce_Production_Time_Ability");
            const bool sabotage = equal(ability.name, "Galactic_Sabotage_Ability");
            if (!mine && !gamble && !price && !time && !sabotage) continue;
            type.mining = type.mining || mine; type.gambling = type.gambling || gamble;
            // WGEP-94: authored values overlay the specific ability constructors. WGEP-168: every mining block is its
            // own source; it is built here and stored under its authored name after its tags are read.
            GalacticMiningBlock mining_block;
            if (mine) {
                mining_block.percentage = Fixed{}; mining_block.absolute = Fixed{}; mining_block.multiplier = Fixed::from_raw(Fixed::scale);
                for (const auto& attribute : ability.attributes)
                    if (equal(attribute.name, "Name")) { data::tag_trace::used_attribute(ability, "Name"); mining_block.name = attribute.value; }
            }
            if (gamble) { type.gambling_chance = Fixed{}; type.gambling_minimum = Fixed{}; type.gambling_maximum = Fixed{}; type.gambling_interval = Fixed{}; }
            GalacticReductionAbility reduction; reduction.price = price;
            // WGEP-93: the two specific constructors initialize these values.
            // Parsing a malformed present value still clears it and refuses.
            reduction.category = 0; reduction.reduction = Fixed{}; reduction.galaxy_wide = false;
            for (const auto& child : ability.children) {
                if ((mine || gamble) && equal(child.name, "Initially_Enabled")) {
                    data::tag_trace::used(child);
                    auto& activation = mine ? mining_block.activation : type.gambling_activation;
                    activation.initially_enabled = data::retail::boolean(child.raw_text);
                    if (!activation.initially_enabled) issue(diagnostics, context, child, IssueKind::bad_value, "expected economic enabled flag");
                    continue;
                }
                if ((mine || gamble) && equal(child.name, "Activation_Style")) {
                    data::tag_trace::used(child);
                    auto& activation = mine ? mining_block.activation : type.gambling_activation;
                    activation.activation_style = trim(child.raw_text); continue;
                }
                const auto list = [&](std::string_view tag, auto& target, bool categories = false) {
                    if (!equal(child.name, tag)) return false;
                    data::tag_trace::used(child); target = names(child.raw_text, categories); return true;
                };
                const auto value = [&](std::string_view tag, auto& target) {
                    if (!equal(child.name, tag) || data::retail::is_placeholder(child.raw_text)) return false;
                    data::tag_trace::used(child); target = number(diagnostics, context, child); return true;
                };
                if (mine) {
                    if (value("Percentage_Income_Modifier", mining_block.percentage)
                        || value("Absolute_Income_Modifier", mining_block.absolute)
                        || value("Additional_Multiplier_On_Mining_Colonies", mining_block.multiplier)) continue;
                } else if (gamble) {
                    if (value("Chance_To_Win", type.gambling_chance) || value("Min_Income_Modifier", type.gambling_minimum)
                        || value("Max_Income_Modifier", type.gambling_maximum) || value("Evaluation_Interval_In_Secs", type.gambling_interval)) continue;
                } else if (sabotage) {
                    // WGEP-163/165: the only sabotage tags this consumer applies; the other sabotage tags keep their rows.
                    if (equal(child.name, "Can_Halt_Credit_Production")) {
                        data::tag_trace::used(child); type.credit_halt = data::retail::boolean(child.raw_text);
                        if (!type.credit_halt) issue(diagnostics, context, child, IssueKind::bad_value, "expected credit-halt flag");
                    } else (void)value("Duration_Of_Credit_Halt", type.credit_halt_seconds);
                } else {
                    if (equal(child.name, "Initially_Enabled")) {
                        data::tag_trace::used(child); reduction.initially_enabled = data::retail::boolean(child.raw_text);
                        if (!reduction.initially_enabled) issue(diagnostics, context, child, IssueKind::bad_value, "expected reduction enabled flag");
                        continue;
                    }
                    if (equal(child.name, "Activation_Style")) {
                        data::tag_trace::used(child); reduction.activation_style = trim(child.raw_text);
                        continue;
                    }
                    if (list("Applicable_Unit_Categories", reduction.included_categories, true)
                        || list("Excluded_Unit_Categories", reduction.excluded_categories, true)
                        || list("Applicable_Unit_Types", reduction.included_types)
                        || list("Excluded_Unit_Types", reduction.excluded_types)) continue;
                    if (equal(child.name, "Stacking_Category")) {
                        data::tag_trace::used(child);
                        // LSA-24; an empty or TBD value changes nothing (AU-80).
                        if (!data::retail::is_placeholder(child.raw_text)) reduction.category = whole_number(diagnostics, context, child);
                    } else if (equal(child.name, "Galaxy_Wide")) {
                        data::tag_trace::used(child); reduction.galaxy_wide = data::retail::boolean(child.raw_text);
                        if (!reduction.galaxy_wide) issue(diagnostics, context, child, IssueKind::bad_value, "expected reduction galaxy-wide flag");
                    } else (void)value(price ? "Price_Reduction_Percentage" : "Time_Reduction_Percentage", reduction.reduction);
                }
            }
            if (mine) {
                // WGEP-168: a repeated name rewrites its source in place; distinct (or unnamed) blocks are distinct sources.
                const auto same = std::find_if(type.mining_blocks.begin(), type.mining_blocks.end(), [&](const auto& row) {
                    return !mining_block.name.empty() && equal(row.name, mining_block.name); });
                if (same != type.mining_blocks.end()) *same = std::move(mining_block);
                else type.mining_blocks.push_back(std::move(mining_block));
            }
            if (price || time) type.reductions.push_back(std::move(reduction));
            // LSA-27 (debug build, ability data validation): a halt of zero or less is reported and becomes ten seconds.
            // An omitted duration stays open for the setup.
            if (sabotage && type.credit_halt.value_or(false) && type.credit_halt_seconds && type.credit_halt_seconds->raw() <= 0) {
                for (const auto& child : ability.children) if (equal(child.name, "Duration_Of_Credit_Halt")) {
                    issue(diagnostics, context, child, IssueKind::bad_value, "a credit halt lasts longer than 0; 10 seconds used as FoC does");
                    break;
                }
                type.credit_halt_seconds = Fixed::from_raw(10 * Fixed::scale);
            }
            if (gamble) {
                // WGEP-11 (debug build, ability data validation): an out-of-range value is reported
                // and reset to 0 (Min_Income_Modifier outside [-1, 0], a negative maximum or
                // interval, Chance_To_Win outside [0, 1]); the ability keeps its other values.
                const auto one = Fixed::from_raw(Fixed::scale);
                const auto reset = [&](std::string_view tag, std::optional<Fixed>& target, bool out_of_range) {
                    if (!target || !out_of_range) return;
                    for (const auto& child : ability.children) if (equal(child.name, tag)) {
                        issue(diagnostics, context, child, IssueKind::bad_value, "out of the ability's range; reset to 0 as FoC does");
                        break;
                    }
                    target = Fixed{};
                };
                const auto& minimum = type.gambling_minimum;
                reset("Min_Income_Modifier", type.gambling_minimum,
                    minimum && (minimum->raw() < -one.raw() || minimum->raw() > 0));
                reset("Max_Income_Modifier", type.gambling_maximum, type.gambling_maximum && type.gambling_maximum->raw() < 0);
                reset("Chance_To_Win", type.gambling_chance,
                    type.gambling_chance && (type.gambling_chance->raw() < 0 || type.gambling_chance->raw() > one.raw()));
                reset("Evaluation_Interval_In_Secs", type.gambling_interval, type.gambling_interval && type.gambling_interval->raw() < 0);
            }
        }
        result.issues.insert(result.issues.end(), diagnostics.issues.begin(), diagnostics.issues.end());
        if (type.mining_colony || type.mining || type.gambling || !type.reductions.empty() || type.credit_halt.value_or(false)) result.types.push_back(std::move(type));
    }
    return result;
}

} // namespace eawr::units
