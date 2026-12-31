#include "unit_internal.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/text.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cassert>
#include <cstddef>
#include <functional>
#include <iterator>
#include <system_error>
#include <tuple>
#include <unordered_map>

namespace eawr::units {

struct IndexedCollisionTriangles::Storage final {
    std::vector<Vec3> vertices;
    std::vector<Indices> indices;
    std::optional<std::pair<Fixed, Fixed>> bounds;
};

IndexedCollisionTriangles::IndexedCollisionTriangles(std::vector<Vec3> vertices, std::vector<Indices> indices) {
    if (indices.empty()) return;
    auto storage = std::make_shared<Storage>();
    storage->vertices = std::move(vertices);
    storage->indices = std::move(indices);
    // Summarize referenced coordinates only, even for a caller supplying unused vertices.
    for (const auto& triangle : storage->indices) for (const auto index : triangle) {
        assert(index < storage->vertices.size());
        const auto& point = storage->vertices[index];
        for (const auto coordinate : {point.x, point.y, point.z}) {
            if (!storage->bounds) storage->bounds = std::pair{coordinate, coordinate};
            else {
                storage->bounds->first = std::min(storage->bounds->first, coordinate);
                storage->bounds->second = std::max(storage->bounds->second, coordinate);
            }
        }
    }
    storage_ = std::move(storage);
}

std::size_t IndexedCollisionTriangles::size() const noexcept { return storage_ ? storage_->indices.size() : 0; }

IndexedCollisionTriangles::Triangle IndexedCollisionTriangles::operator[](const std::size_t index) const noexcept {
    const auto& corners = storage_->indices[index];
    return {storage_->vertices[corners[0]], storage_->vertices[corners[1]], storage_->vertices[corners[2]]};
}

std::span<const Vec3> IndexedCollisionTriangles::vertices() const noexcept {
    return storage_ ? std::span<const Vec3>(storage_->vertices) : std::span<const Vec3>{};
}

std::span<const IndexedCollisionTriangles::Indices> IndexedCollisionTriangles::indices() const noexcept {
    return storage_ ? std::span<const Indices>(storage_->indices) : std::span<const Indices>{};
}

std::size_t IndexedCollisionTriangles::capacity_bytes() const noexcept {
    return storage_ ? storage_->vertices.capacity() * sizeof(Vec3)
        + storage_->indices.capacity() * sizeof(Indices) + sizeof(Storage) : 0;
}

std::optional<std::pair<Fixed, Fixed>> IndexedCollisionTriangles::coordinate_bounds() const noexcept {
    return storage_ ? storage_->bounds : std::nullopt;
}

bool IndexedCollisionTriangles::shares_storage_with(const IndexedCollisionTriangles& other) const noexcept {
    return storage_ == other.storage_;
}

bool operator==(const IndexedCollisionTriangles& a, const IndexedCollisionTriangles& b) {
    if (a.shares_storage_with(b)) return true;
    if (a.size() != b.size()) return false;
    for (std::size_t index = 0; index < a.size(); ++index) if (a[index] != b[index]) return false;
    return true;
}

std::optional<std::string> collision_capability_error(const UnitType& unit) {
    if (!unit.collision) return std::nullopt;
    const auto scale = unit.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
    const auto limit = sim::tactical::max_combat_distance * Fixed::scale;
    const auto allowed = [&](const Fixed coordinate) {
        const auto scaled = sim::math::multiply(coordinate, scale);
        return scaled && scaled.value().raw() >= -limit && scaled.value().raw() <= limit;
    };
    for (const auto& mesh : unit.collision_meshes) {
        const auto bounds = mesh.triangles.coordinate_bounds();
        // Fixed multiplication is monotonic (also for negative/zero scale). If both
        // extrema fit, every original coordinate fits; otherwise retain first-failure order.
        if (!bounds || (allowed(bounds->first) && allowed(bounds->second))) continue;
        for (const auto triangle : mesh.triangles) for (const auto& point : triangle)
            for (const auto coordinate : {point.x, point.y, point.z}) {
                const auto scaled = sim::math::multiply(coordinate, scale);
                if (!scaled || scaled.value().raw() < -limit || scaled.value().raw() > limit)
                    return "reachable type " + unit.id + " mesh " + mesh.name
                        + " coordinate " + (scaled ? "raw " + std::to_string(scaled.value().raw())
                                                   : "unrepresentable after scale, source raw " + std::to_string(coordinate.raw()))
                        + " exceeds cap " + std::to_string(sim::tactical::max_combat_distance) + " units (DG-36)";
            }
    }
    return std::nullopt;
}

} // namespace eawr::units

namespace eawr::units::detail {
namespace {

[[nodiscard]] bool space(const char value) noexcept {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f' || value == '\v';
}

[[nodiscard]] std::optional<std::string> attribute(const data::XmlNode& node, const std::string_view name) {
    for (const auto& item : node.attributes) {
        if (!iequals(item.name, name)) continue;
        data::tag_trace::used_attribute(node, item.name);
        return item.value;
    }
    return std::nullopt;
}

[[nodiscard]] std::vector<std::string> child_tokens(const data::XmlNode& node, const std::string_view name) {
    std::vector<std::string> result;
    for (const auto& child : node.children) {
        if (!iequals(child.name, name)) continue;
        data::tag_trace::used(child);
        for (auto& token : tokens(child.raw_text)) result.push_back(std::move(token));
    }
    return result;
}

// child_tokens for a mask tag, which also splits on `|`.
[[nodiscard]] std::vector<std::string> mask_tokens(const data::XmlNode& node, const std::string_view name) {
    std::vector<std::string> result;
    for (const auto& child : node.children) {
        if (!iequals(child.name, name)) continue;
        data::tag_trace::used(child);
        std::string spaced = child.raw_text;
        std::replace(spaced.begin(), spaced.end(), '|', ' ');
        for (auto& token : tokens(spaced)) result.push_back(std::move(token));
    }
    return result;
}

void record(Report& report, const data::XmlDocument& document) {
    report.input({document.source.logical_path, document.source.source_id, document.source.layer_id,
                  document.input_sha256});
}

// gameconstants.xml scalars the M2 combat tickets read. Booleans load as 0/1; a list
// (Diminishing_Firepower) keeps its text.
constexpr std::string_view combat_scalars[] = {
    "Stealth_Detection_Time", // WST-09: optional; the debug build defaults to 1.0 s.
    "Diminishing_Firepower",              // #74
    "Asteroid_Field_Damage",
    "Asteroid_Field_Damage_Rate",
    "Nebula_Ability_Disable_Time",
    "Ion_Storm_Shield_Disable_Time",
    "Under_Construction_Damage_Multiplier",
    "ShieldRechargeIntervalInSecs",
    "EnergyRechargeIntervalInSecs",
    "EnergyToShieldExchangeRate",
    "Depleted_Shield_Damage_Increment",
    "Depleted_Shield_Disable_Time",
    "Depleted_Shield_Regen_Cap",
    "Hull_Vs_Hard_Points_Health_Constraint",
    "Hardpoint_Recharge_Cutoff_For_Opportunity_Fire",
    "Melee_Cutoff_Range", // WWP-27: a melee type omits the target craft's team radius
    "Engines_Disabled_Speed_Modifier",
    "Space_Elevated_Vulnerability_Duration",
    "Space_Elevated_Vulnerability_Factor",
    "Space_Reinforcement_Collision_Check_Distance", // WR-25
    "Object_Max_Speed_Multiplier_Space",
    "Auto_Rotate_For_Space_Targeting",
    "Bombing_Run_Reduction_Per_Squadron_Percent",
    "Object_Max_Health_Multiplier_Space", // #72
    "Health_Low_Percent_Threshold",       // #72
    "MaxRotationsSpace",                  // #70
    "XYExpansionDistanceSpace",           // #70
    "TurnInPlaceSlowdownCorvette",        // #70
    "TurnInPlaceSlowdownFrigate",         // #70
    "TurnInPlaceSlowdownCapital",         // #70
    "WaitOperatorSpeedCoefficient",       // #71
    "WaitOperatorBaseFrameTime",          // #71
    "WaitOperatorCostCoefficient",        // #71
    "MinObstacleCostSpace",               // #71
    "CurrentPathCostCoefficientSpace",    // #71
    "OccupationRadiusCoefficientSpace",   // #71
    "SpacePathFailureDistanceCutoffCoefficient",  // #71
    "SpacePathFailureMaxExpansionsCoefficient",   // #71
    "SpacePathFailureRotationExpansionIncrement", // #71
    "SpacePathFailureForwardExpansionIncrement",  // #71
    "SpacePathfindMaxExpansions",         // #71
    "SpacePathingTries",                  // #71
    "SpaceObjectTrackingInterval",        // #71
    "SpaceObjectTrackingTreeCount",       // #71
    "DestinationSearchRadiusIncrementSpace", // #266
    "MovementReevaluationFrameCount",     // OR-06
    "MaxWaypointsPerPath",               // HCB-58
    "Space_Guard_Range",                  // OR-14
    "MP_Default_Credits",                 // #530 PU-01
    "MP_Default_Start_Tech_Level",        // WPR-02
    "MP_Default_Max_Tech_Level",          // WPR-02
    "Tactical_Build_Time_Multiplier",     // #530 PU-13
    "Max_Build_Queue",                   // PU-14: optional signed integer, default 5
    "Credit_Cap_Per_Planet",              // WGT-27
    "Space_Station_Destruction_Forces_Retreat", // WGM-51
    "Allow_Reinforcement_Percentage_Normalized", // #530 PU-21
    "FormationMinimumSideError",          // #599
    "FormationMaximumSideError",          // #599
    "SpaceIdleMovementSpeed",             // WSQ-05 (#8117)
    "SpacePathfindFrameDelayDelta", "SpaceStaticObstacleAvoidanceBonusDistance",
    "AI_SpaceThreatDecayStep",            // WTA-30: optional; the debug build defaults to 1.0
    "OffMapCostPenalty",                  // AV-22: optional; the debug build defaults to 5.0
    "Sensor_Jamming_Time",                // FC-78: optional seconds
};

// LMF-02..LMF-05: the game constants a land group move reads (docs/behaviour/walks/land-pathing.md). Land tables only, and
// optional: a table without them keeps one destination per squad.
constexpr std::string_view land_formation_scalars[] = {
    "Max_Formation_Area", "VehicleFormationRecruitmentDistance", "InfantryFormationRecruitmentDistance",
    "BetweenFormationSpacing", "Destination_Collision_Query_Extension",
    "MinimumStoppedVsStoppedOverlapCoefficient", "CloseEnoughAngleForMoveStart", "XYExpansionDistanceLand",
    "Base_Land_Targeting_Arc_Angle_Coefficient", "Solo_Attack_Range", "Short_Range_Attack_Formation_Coefficient",
};

// LC-102: the factor an occupant's weapon ranges grow by while it is inside a garrison structure. Land tables only; an
// unauthored constant leaves occupants at their ordinary range.
constexpr std::string_view land_garrison_scalars[] = {"Garrisoned_Max_Attack_Distance_Multiplier"};

// WLAB-08: how long a Force-disabled unit stays disabled after a carrier last reached it (seconds). Land tables only; any
// decimal is kept (the rule clamps a value under 0.1 s to 0), and an unauthored constant leaves the stock window.
// WLAB-13: the factor a formation row layout multiplies member spacing by while SPREAD_OUT is on; an unauthored constant
// leaves the spacing as it is.
constexpr std::string_view land_ability_scalars[] = {"Max_Remote_Bombs_Per_Player", "Force_Ability_Disable_Time", "Spread_Out_Spacing_Coefficient", "Stealth_Detection_Time",
    // LC-110/112: how far ahead a crusher is seen coming, and the speed factor of infantry that runs from it.
    "MinLandPredictionDistance", "Fleeing_Infantry_Speed_Bonus",
    "LandPredictionTimeInterval"};

// LBS-01/03: how long a lowered base shield waits before it rises again (seconds); LBS-08: the speed and damage factors of a
// unit on the edge of an enemy dome. Land tables only; unauthored keeps the engine defaults of 10 seconds and 1.
constexpr std::string_view land_shield_scalars[] = {"Base_Shield_Delay_Time", "Base_Shield_Speed_Modifier", "Base_Shield_Vulnerability_Modifier"};

// #8608 P3: how FoC's database map reads each GameConstants scalar, by the engine tag table's value type
// (docs/tag-coverage/engine-tags.json, table kind game-constants). A tag not listed is a float, the common
// type; tests/ci/test_game_constant_kinds.py checks this table against the engine table.
enum class ConstantKind : std::uint8_t { real, integer, boolean, list };
struct ConstantKindRow { std::string_view tag; ConstantKind kind; };
constexpr ConstantKindRow constant_kinds[] = {
    {"Diminishing_Firepower", ConstantKind::list},
    {"Auto_Rotate_For_Space_Targeting", ConstantKind::boolean},
    {"Space_Station_Destruction_Forces_Retreat", ConstantKind::boolean},
    {"SpacePathfindMaxExpansions", ConstantKind::integer}, {"SpacePathingTries", ConstantKind::integer},
    {"SpaceObjectTrackingInterval", ConstantKind::integer}, {"SpaceObjectTrackingTreeCount", ConstantKind::integer},
    {"MovementReevaluationFrameCount", ConstantKind::integer}, {"MaxWaypointsPerPath", ConstantKind::integer},
    {"MP_Default_Credits", ConstantKind::integer}, {"MP_Default_Start_Tech_Level", ConstantKind::integer},
    {"MP_Default_Max_Tech_Level", ConstantKind::integer}, {"Max_Build_Queue", ConstantKind::integer},
    {"SpacePathfindFrameDelayDelta", ConstantKind::integer},
    {"Max_Remote_Bombs_Per_Player", ConstantKind::integer},
};

[[nodiscard]] ConstantKind constant_kind(const std::string_view tag) {
    for (const auto& row : constant_kinds) {
        if (iequals(row.tag, tag)) return row.kind;
    }
    return ConstantKind::real;
}

// AU-80/81 for a GameConstants scalar: the last occurrence that is not an empty or `TBD` placeholder; a tag authored
// only as placeholders leaves `placeholder_only` set and no node (the built-in default stays).
[[nodiscard]] const data::XmlNode* constant_node(const data::XmlNode& root, const std::string_view name,
                                                 bool& placeholder_only) {
    const data::XmlNode* result = nullptr;
    placeholder_only = false;
    for (const auto& child : root.children) {
        if (!iequals(child.name, name)) continue;
        if (data::retail::is_placeholder(child.raw_text)) placeholder_only = true;
        else result = &child;
    }
    placeholder_only = placeholder_only && result == nullptr;
    data::tag_trace::used(result);
    return result;
}

// One authored scalar read as FoC reads its type: a float takes the leading number (text reads 0, a huge value
// saturates, LSL-P1), an integer the C integer parse (LSL-P2, #4992), a boolean the first-letter rule (AU-82).
// A value read other than as written leaves a note, never an unresolved row. A list keeps only its text.
[[nodiscard]] std::optional<Fixed> read_constant(const std::string_view tag, const std::string_view text,
                                                 const ConstantKind kind, Report& report) {
    switch (kind) {
    case ConstantKind::boolean: {
        const auto flag = data::retail::boolean(text);
        return flag ? std::optional<Fixed>{Fixed::from_raw(*flag ? Fixed::scale : 0)} : std::nullopt;
    }
    case ConstantKind::integer: {
        const auto integer = data::retail::integer_value(text);
        if (!integer) return std::nullopt;
        if (!integer->exact) report.note("GameConstants", std::string(tag), std::string(text),
            "LSL-P2: read as the retail integer parse does (text becomes zero; overflow saturates)");
        return Fixed::from_raw(static_cast<std::int64_t>(integer->value) * Fixed::scale);
    }
    case ConstantKind::list:
        return std::nullopt;
    case ConstantKind::real:
        break;
    }
    return real(report, "GameConstants", tag, text);
}

// An optional scalar the land and space tables read only when authored: nothing for an absent or placeholder-only
// tag (a placeholder leaves a note); otherwise the constant read per its registry type.
[[nodiscard]] std::optional<NamedConstant> optional_constant(const data::XmlNode& root, const std::string_view tag,
                                                             Report& report) {
    bool placeholder_only = false;
    const auto* node = constant_node(root, tag, placeholder_only);
    if (node == nullptr) {
        if (placeholder_only) report.note("GameConstants", std::string(tag), {}, "AU-80: empty or TBD constant; the built-in default stays");
        return std::nullopt;
    }
    NamedConstant constant{std::string(tag), std::nullopt, trim(node->raw_text)};
    constant.value = read_constant(tag, constant.text, constant_kind(tag), report);
    return constant;
}

constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
constexpr std::string_view priority_registry = "data/xml/targetingprioritysetfiles.xml";
constexpr std::string_view category_enum_path = "data/xml/enum/gameobjectcategorytype.xml";
constexpr std::string_view property_enum_path = "data/xml/enum/gameobjectpropertiestype.xml";

// The names Hard_Point_Priorities and Hard_Point_Exclusions accept (FoC's hardpoint-type
// converter for priority sets), matched without case.
constexpr std::string_view hard_point_names[] = {"Engine", "Shield_Generator", "Gravity_Well", "Fighter_Bay",
    "Tractor_Beam", "Weapon_Laser", "Weapon_Missile", "Weapon_Torpedo", "Weapon_Ion_Cannon", "Weapon_Mass_Driver",
    "Weapon_Special", "Dummy_Art"};

} // namespace

// An enum value: `0x` hexadecimal or decimal, 64 bits.
[[nodiscard]] std::optional<std::uint64_t> enum_number(const std::string_view text) {
    const auto value = trim(text);
    const bool hex = value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X');
    const auto* begin = value.data() + (hex ? 2 : 0);
    const auto* end = value.data() + value.size();
    std::uint64_t result{};
    const auto [next, error] = std::from_chars(begin, end, result, hex ? 16 : 10);
    if (error != std::errc{} || next != end || begin == end) return std::nullopt;
    return result;
}

namespace {

void load_enum(const vfs::Vfs& filesystem, const std::string_view path, std::vector<EnumValue>& values,
               Report& report) {
    auto document = data::load_document(filesystem, path);
    if (!document) {
        report.missing("EnumDefinition", "file", std::string(path), document.error().message);
        return;
    }
    record(report, document.value());
    data::tag_trace::document(document.value().root);
    for (const auto& child : document.value().root.children) {
        data::tag_trace::used(child);
        const auto value = enum_number(child.raw_text);
        if (!value) {
            report.missing(std::string(path), child.name, trim(child.raw_text), "enum value is not a 64-bit number");
            continue;
        }
        if (enum_value(values, child.name)) {
            report.note(std::string(path), child.name, trim(child.raw_text), "enum name defined again; the first is used");
            continue;
        }
        values.push_back({child.name, *value});
    }
}

// Hardpoint names in a priority set, unknown names reported and dropped.
[[nodiscard]] std::vector<std::string> hard_points(const data::XmlNode& node, const std::string_view tag,
                                                   const std::string& owner, Report& report) {
    std::vector<std::string> result;
    for (auto& name : child_tokens(node, tag)) {
        if (std::none_of(std::begin(hard_point_names), std::end(hard_point_names),
                         [&](const std::string_view known) { return iequals(known, name); })) {
            report.missing(owner, std::string(tag), name, "not a hardpoint type name");
            continue;
        }
        result.push_back(std::move(name));
    }
    return result;
}

} // namespace

void load_enums(const vfs::Vfs& filesystem, UnitTables& tables, Report& report) {
    load_enum(filesystem, category_enum_path, tables.categories, report);
    load_enum(filesystem, property_enum_path, tables.properties, report);
}

std::optional<std::uint64_t> enum_value(const std::vector<EnumValue>& values, const std::string_view name) {
    for (const auto& value : values) {
        if (iequals(value.name, name)) return value.value;
    }
    return std::nullopt;
}

std::uint64_t enum_bits(const std::vector<EnumValue>& values, const std::vector<std::string>& names,
                        const std::string& owner, const std::string_view field, Report& report) {
    std::uint64_t bits = 0;
    for (const auto& name : names) {
        const auto value = enum_value(values, name);
        if (value) {
            bits |= *value;
        } else {
            report.missing(owner, std::string(field), name, "not an enum name");
        }
    }
    return bits;
}

bool land_structure_class(const std::string_view xml_type) {
    for (const auto name : {"GroundStructure", "GroundBase", "GroundBuildable", "SpecialStructure",
                            "SecondaryStructure", "TechBuilding"}) {
        if (iequals(xml_type, name)) return true;
    }
    return false;
}

bool land_block_class(const std::string_view xml_type) {
    return iequals(xml_type, "GroundVehicle") || land_structure_class(xml_type);
}

std::string trim(const std::string_view value) {
    return core::trim(value);
}

std::string lower(const std::string_view value) {
    return core::to_lower(value);
}

std::string upper(const std::string_view value) {
    return core::to_upper(value);
}

bool iequals(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

bool hardpoint_switches(const UnitType& unit, const BattlefieldBonus& bonus) noexcept {
    return !bonus.name.empty() && std::any_of(unit.hardpoints.begin(), unit.hardpoints.end(), [&](const Hardpoint& point) {
        return point.type == HardpointType::enable_special_ability && iequals(point.special_ability_name, bonus.name);
    });
}

std::vector<std::string> tokens(const std::string_view text) {
    std::vector<std::string> result;
    std::string current;
    for (const char item : text) {
        if (item == ',' || space(item)) {
            if (!current.empty()) result.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(item);
        }
    }
    if (!current.empty()) result.push_back(std::move(current));
    return result;
}

std::optional<Fixed> number(const std::string_view text) {
    std::string value = trim(text);
    if (value.size() > 1 && (value.back() == 'f' || value.back() == 'F')) value.pop_back();
    auto parsed = Fixed::from_decimal(value);
    if (!parsed) return std::nullopt;
    return parsed.value();
}

std::optional<std::int32_t> read_integer(std::string_view text, Report& report,
    const std::string_view owner, const std::string_view field) {
    const auto value = data::retail::integer_value(text);
    if (!value) return std::nullopt;
    if (!value->exact) {
        report.note(std::string(owner), std::string(field), std::string(text),
            "PR-C4 / LSL-P2: retail signed integer prefix retained (text becomes zero; overflow saturates)");
    }
    return value->value;
}

std::optional<bool> boolean(const std::string_view text) {
    return data::retail::boolean(text); // AU-82
}

std::string model_path(const std::string_view name) {
    std::string value = lower(trim(name));
    std::replace(value.begin(), value.end(), '\\', '/');
    if (value.empty()) return {};
    if (!value.ends_with(".alo")) value += ".alo";
    return "data/art/models/" + value;
}

const data::XmlNode* Object::single(const std::string_view tag) {
    read_single.insert(lower(tag));
    // ML-24: placeholders leave an earlier or inherited value intact, including nested records.
    return data::retail::single(layers, tag);
}

void Object::record_sources(std::vector<TagSource>& sources, std::initializer_list<std::string_view> tags,
                            std::size_t slot) const {
    // Match single(), including placeholder inheritance, without claiming a tag read or reporting duplicates.
    const data::tag_trace::Unrecorded lookup_only;
    for (const auto tag : tags)
        if (const auto* node = data::retail::single(layers, tag))
            sources.push_back({tag, authored_source(node->source), slot});
}

std::string Object::text(const std::string_view tag) {
    const auto* node = single(tag);
    return node == nullptr ? std::string{} : trim(node->raw_text);
}

std::optional<Fixed> Object::absent_value(const std::string_view tag, Report& report, const bool required) const {
    if (!required) return std::nullopt;
    // AU-80/81: an authored empty or TBD value changes nothing, so the type default stays (no refusal row).
    if (authored_placeholder(tag)) {
        report.note(effective->object_id, std::string(tag), {},
                    "AU-80: empty or TBD value; the earlier or default value stays");
    } else {
        report.missing(effective->object_id, std::string(tag), {}, "required tag is absent");
    }
    return std::nullopt;
}

std::optional<Fixed> Object::whole(const std::string_view tag, Report& report, const bool required) {
    const auto* node = single(tag);
    if (node == nullptr) return absent_value(tag, report, required);
    // LSA-P1: an integer-typed tag keeps the whole part (`12.5` reads 12, text reads 0, overflow saturates).
    const auto value = read_integer(node->raw_text, report, effective->object_id, tag);
    if (!value) return std::nullopt;
    return Fixed::from_raw(static_cast<std::int64_t>(*value) * Fixed::scale);
}

bool Object::authored_placeholder(const std::string_view tag) const {
    for (const auto* layer : layers) {
        if (layer == nullptr) continue;
        for (const auto& child : layer->root.children) {
            if (data::retail::object_tag_matches(child.name, tag) && child.children.empty()
                && data::retail::is_placeholder(child.raw_text)) return true;
        }
    }
    return false;
}

std::optional<Fixed> Object::fixed(const std::string_view tag, Report& report, const bool required) {
    const auto* node = single(tag);
    if (node == nullptr) return absent_value(tag, report, required);
    return real(report, effective->object_id, tag, node->raw_text);
}

std::optional<Fixed> real(Report& report, const std::string_view owner, const std::string_view tag, const std::string_view raw) {
    // LSL-P1 / AU-82: the leading number counts, text reads 0, a huge value saturates (never an unresolved row).
    const std::string text = trim(raw);
    auto value = data::retail::float_value(text);
    if (value && !value->exact && text.size() > 1 && (text.back() == 'f' || text.back() == 'F')) {
        // One C float suffix (`1.0f`) is ordinary authoring, not trailing text.
        if (const auto bare = data::retail::float_value(std::string_view(text).substr(0, text.size() - 1));
            bare && bare->exact) value = bare;
    }
    if (!value) return std::nullopt; // an empty or TBD value changes nothing (AU-80/81)
    if (!value->exact) report.note(std::string(owner), std::string(tag), text, "read as the retail float parse does (LSL-P1)");
    return value->value;
}

Fixed row_real(Report& report, const std::string_view owner, const std::string_view tag, const std::string_view token) {
    if (const auto value = real(report, owner, tag, token)) return *value;
    report.note(std::string(owner), std::string(tag), std::string(token), "LSL-P1: a placeholder token inside a row reads 0");
    return Fixed{};
}

Vec3 retail_vec3(Report& report, const std::string_view owner, const std::string_view tag, const std::string_view text) {
    const auto entries = tokens(text);
    Vec3 result{};
    Fixed* const parts[3] = {&result.x, &result.y, &result.z};
    for (std::size_t index = 0; index < 3 && index < entries.size(); ++index)
        *parts[index] = row_real(report, owner, tag, entries[index]);
    if (!entries.empty() && entries.size() != 3)
        report.note(std::string(owner), std::string(tag), trim(text),
                    "LSL-12: expected three entries; the first three are read and a missing one stays zero");
    return result;
}

Fixed ability_distance(Report& report, const std::string_view owner, const std::string_view tag, const std::string_view text,
                       const Fixed value, const bool positive) {
    const auto edge = sim::tactical::max_combat_distance * Fixed::scale;
    const auto low = positive ? std::int64_t{1} : std::int64_t{0};
    if (value.raw() >= low && value.raw() <= edge) return value;
    const auto effective = value.raw() < low ? low : edge;
    report.note(std::string(owner), std::string(tag), trim(text),
        std::string("the ability table holds a ") + (positive ? "positive radius" : "reach") + " up to " +
            std::to_string(sim::tactical::max_combat_distance) + " units: kept at the nearest edge (" +
            std::to_string(effective) + " raw) so the type still loads (LSL-P1)");
    return Fixed::from_raw(effective);
}

std::optional<Fixed> Object::retail_float(const std::string_view tag, Report& report) {
    return fixed(tag, report, false);
}

std::optional<std::int32_t> Object::integer(const std::string_view tag, Report& report, const bool required) {
    const auto* node = single(tag);
    if (node == nullptr) {
        (void)absent_value(tag, report, required);
        return std::nullopt;
    }
    return read_integer(node->raw_text, report, effective->object_id, tag);
}

std::vector<const data::XmlNode*> Object::list(const std::string_view tag, Report& report) const {
    std::vector<const data::XmlNode*> result;
    std::string authored_by;
    for (const auto* layer : layers) {
        std::vector<const data::XmlNode*> found;
        for (const auto& child : layer->root.children) {
            if (iequals(child.name, tag)) found.push_back(&child);
        }
        if (found.empty()) continue;
        if (result.empty()) {
            for (const auto* node : found) data::tag_trace::used(node);
            result = std::move(found);
            authored_by = layer->id;
        } else {
            report.note(effective->object_id, std::string(tag), layer->id,
                        "list tag also authored by base layer; the derived layer " + authored_by + " is used");
        }
    }
    return result;
}

std::vector<const data::XmlNode*> Object::ability_lists(const std::string_view tag) const {
    std::vector<const data::XmlNode*> result;
    for (auto remaining = layers.size(); remaining > 0; --remaining) {
        const auto visit = [&](const auto& self, const data::XmlNode& node) -> void {
            bool nested_list = false;
            if (!node.children.empty()) {
                for (const auto& attribute : node.attributes) {
                    if (!iequals(attribute.name, "SubObjectList")) continue;
                    if (iequals(node.name, tag)) data::tag_trace::used_attribute(node, attribute.name);
                    nested_list = attribute.value == "Yes";
                    break;
                }
            }
            if (iequals(node.name, tag)) {
                const auto dispatch = [&] {
                    data::tag_trace::used(node);
                    if (remaining != layers.size()) result.clear();
                    result.push_back(&node);
                };
                if (!data::retail::is_placeholder(node.raw_text)) dispatch();
                if (nested_list) dispatch();
            }
            // WABL-01: an unmarked container is visited recursively; a list is handed
            // to its own decoder, whose children are not ordinary object fields.
            if (!nested_list) for (const auto& child : node.children) self(self, child);
        };
        for (const auto& node : layers[remaining - 1]->root.children) visit(visit, node);
    }
    return result;
}

void Object::note_duplicates(Report& report) const {
    for (const auto* layer : layers) {
        std::map<std::string, std::vector<std::string>> seen;
        for (const auto& child : layer->root.children) {
            const auto key = lower(child.name);
            if (read_single.contains(key)) seen[key].push_back(trim(child.raw_text));
        }
        for (const auto& [tag, values] : seen) {
            if (values.size() < 2) continue;
            std::string joined;
            for (const auto& value : values) joined += (joined.empty() ? "" : " | ") + value;
            report.note(layer->id, tag, joined, "single-value tag authored " + std::to_string(values.size()) +
                        " times in one layer; the last non-placeholder occurrence is used");
        }
    }
}

AuthoredSource authored_source(const data::SourceLocation& source) {
    return {source.logical_path, source.layer_id, source.line};
}

AuthoredSource authored_source(const Object& object) {
    return object.layers.empty() ? AuthoredSource{} : authored_source(object.layers.front()->root.source);
}

std::optional<Object> resolve(const data::Catalog& catalog, const std::string_view id,
                              const data::Category category, const std::string_view owner,
                              const std::string_view field, Report& report) {
    auto resolved = catalog.resolve_shared(id, category);
    if (!resolved) {
        report.missing(std::string(owner), std::string(field), std::string(id), resolved.error().message);
        return std::nullopt;
    }
    Object result{std::move(resolved).value(), {}, {}};
    for (const auto& name : result.effective->chain) {
        const auto* definition = catalog.find(name, category);
        if (definition != nullptr) result.layers.push_back(definition);
    }
    return result;
}

std::optional<std::size_t> bone_index(const assets::Model& model, const std::string_view bone) {
    core::load_profile::Scope lookup_scope(core::load_profile::Phase::bone_lookup);
    core::load_profile::count(core::load_profile::Counter::bone_lookups);
    for (std::size_t index = 0; index < model.bones.size(); ++index) {
        if (iequals(model.bones[index].name, bone)) {
            core::load_profile::count(core::load_profile::Counter::bone_scan_steps, index + 1);
            return index;
        }
    }
    core::load_profile::count(core::load_profile::Counter::bone_scan_steps, model.bones.size());
    return std::nullopt;
}

namespace {

void include_point(std::optional<CollisionBounds>& box, const Vec3& point) {
    if (!box) {
        box = CollisionBounds{point, point};
        return;
    }
    box->min = {std::min(box->min.x, point.x), std::min(box->min.y, point.y), std::min(box->min.z, point.z)};
    box->max = {std::max(box->max.x, point.x), std::max(box->max.y, point.y), std::max(box->max.z, point.z)};
}

// The eight corners of a box, each moved by `frame` into `into`.
void include_placed(std::optional<CollisionBounds>& into, const CollisionBounds& box, const sim::math::Mat3x4& frame) {
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 local{(corner & 1) != 0 ? box.max.x : box.min.x, (corner & 2) != 0 ? box.max.y : box.min.y,
            (corner & 4) != 0 ? box.max.z : box.min.z};
        if (const auto placed = sim::math::transform_point(frame, local)) include_point(into, placed.value());
    }
}

enum class Meshes : std::uint8_t { collidable, model_box, every };

std::optional<CollisionBounds> mesh_union(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames, const Meshes pick, std::vector<CollisionBounds>* crushers = nullptr) {
    std::optional<CollisionBounds> result;
    for (const auto& mesh : model.meshes) {
        if (crushers && !iequals(std::string_view(mesh.name).substr(0, 7), "CRUSHER")) continue;
        // FD-10: an authored model box wins over triangle collision, independently of its mask.
        if ((pick == Meshes::model_box && !iequals(mesh.name, "COLLISIONBOX"))
            || (pick == Meshes::collidable && !mesh.collidable)) continue;
        const auto low = scene::fixed_from_binary32(mesh.bounds_min.x);
        const auto low_y = scene::fixed_from_binary32(mesh.bounds_min.y);
        const auto low_z = scene::fixed_from_binary32(mesh.bounds_min.z);
        const auto high = scene::fixed_from_binary32(mesh.bounds_max.x);
        const auto high_y = scene::fixed_from_binary32(mesh.bounds_max.y);
        const auto high_z = scene::fixed_from_binary32(mesh.bounds_max.z);
        if (!low || !low_y || !low_z || !high || !high_y || !high_z) continue;
        const auto frame = mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < frames.size()
            ? frames[static_cast<std::size_t>(mesh.bone)]
            : sim::math::identity_matrix();
        include_placed(result, {{low.value(), low_y.value(), low_z.value()}, {high.value(), high_y.value(), high_z.value()}},
            frame);
        if (crushers && result) {
            crushers->push_back(*result);
            result.reset();
        }
        if (pick == Meshes::model_box) break; // FD-10: the first authored named sub-object supplies the box
    }
    return result;
}

} // namespace

bool rounded_model(const assets::Source& source) {
    const auto name = std::string_view(source.logical_path).substr(source.logical_path.find_last_of('/') + 1);
    return source.origin == vfs::AssetOrigin::archive && (source.layer_id == "base" || source.layer_id == "expansion")
        && (iequals(name, "nv_jedicruiser.alo") || iequals(name, "rv_gargantuan.alo"));
}

core::Result<Fixed> bone_value(const assets::Bone& bone, const std::size_t row, const std::size_t column, const bool rounded) {
    auto value = scene::fixed_from_binary32(bone.relative_transform[row * 4 + column]);
    if (!value || !rounded) return value;
    const std::int64_t step = Fixed::scale / (column == 3 ? 512 : 8192);
    const auto raw = value.value().raw();
    const auto steps = ((raw < 0 ? -raw : raw) + step / 2) / step * step;
    return core::Result<Fixed>::success(Fixed::from_raw(raw < 0 ? -steps : steps));
}

std::optional<sim::tactical::LandWeaponAnimation::Key> animation_key(const assets::AnimationSample& sample) {
    const auto x = scene::fixed_from_binary32(sample.rotation.x), y = scene::fixed_from_binary32(sample.rotation.y);
    const auto z = scene::fixed_from_binary32(sample.rotation.z), w = scene::fixed_from_binary32(sample.rotation.w);
    const auto tx = scene::fixed_from_binary32(sample.translation.x), ty = scene::fixed_from_binary32(sample.translation.y);
    const auto tz = scene::fixed_from_binary32(sample.translation.z), sx = scene::fixed_from_binary32(sample.scale.x);
    const auto sy = scene::fixed_from_binary32(sample.scale.y), sz = scene::fixed_from_binary32(sample.scale.z);
    if (!x || !y || !z || !w || !tx || !ty || !tz || !sx || !sy || !sz) return {};
    const auto q = sim::math::normalize(sim::math::Quat{x.value(), y.value(), z.value(), w.value()});
    if (!q) return {};
    return sim::tactical::LandWeaponAnimation::Key{
        {tx.value(), ty.value(), tz.value()}, {sx.value(), sy.value(), sz.value()}, q.value()};
}

std::optional<CollisionBounds> collision_bounds(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames, const bool model_box) {
    return mesh_union(model, frames, model_box ? Meshes::model_box : Meshes::collidable);
}

std::vector<CollisionBounds> crusher_bounds(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames) {
    std::vector<CollisionBounds> boxes;
    mesh_union(model, frames, Meshes::every, &boxes);
    return boxes;
}

void add_attached_bounds(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, std::optional<CollisionBounds>& box) {
    if (const auto attached = mesh_union(model, frames, Meshes::every)) include_placed(box, *attached, base);
}

void include_bounds(std::optional<CollisionBounds>& box, const CollisionBounds& added) {
    include_point(box, added.min);
    include_point(box, added.max);
}

namespace {
template <class Admit>
void append_meshes(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, const std::uint32_t hardpoint, std::vector<CollisionMesh>& out, const Admit& admit) {
    const bool rounded = rounded_model(model.source);
    for (const auto& mesh : model.meshes) {
        if (!admit(mesh)) continue;
        CollisionMesh entry;
        entry.name = mesh.name;
        entry.hardpoint = hardpoint;
        // FD-10: code-hidden collision proxies still collide; only pose hiding gates the query.
        entry.pose_visible = true;
        // FD-10: a hidden reference-pose ancestor hides this renderable as well.
        auto bone = mesh.bone;
        for (std::size_t visited = 0; visited < model.bones.size() && bone >= 0
            && static_cast<std::size_t>(bone) < model.bones.size(); ++visited) {
            const auto& parent = model.bones[static_cast<std::size_t>(bone)];
            entry.pose_visible = entry.pose_visible && parent.visible;
            bone = parent.parent;
        }
        std::vector<Vec3> vertices;
        std::vector<IndexedCollisionTriangles::Indices> triangles;
        struct PointHash final {
            std::size_t operator()(const std::array<std::int64_t, 3>& point) const noexcept {
                std::size_t seed = 0;
                for (const auto coordinate : point)
                    seed ^= std::hash<std::int64_t>{}(coordinate) + std::size_t{0x9e3779b9U} + (seed << 6U) + (seed >> 2U);
                return seed;
            }
        };
        std::unordered_map<std::array<std::int64_t, 3>, std::uint32_t, PointHash> vertex_index;
        const auto frame_of = [&](const std::int64_t bone) {
            auto local = bone >= 0 && static_cast<std::size_t>(bone) < frames.size()
                ? frames[static_cast<std::size_t>(bone)]
                : sim::math::identity_matrix();
            return sim::math::compose(base, local);
        };
        const auto mesh_frame = frame_of(mesh.bone);
        if (!mesh_frame) continue;
        for (const auto& submesh : mesh.submeshes) {
            // A skinned vertex follows its first bone; a rigid one its mesh's bone.
            std::vector<Vec3> placed;
            placed.reserve(submesh.vertices.size());
            bool usable = true;
            for (const auto& vertex : submesh.vertices) {
                const auto x = scene::fixed_from_binary32(vertex.position.x);
                const auto y = scene::fixed_from_binary32(vertex.position.y);
                const auto z = scene::fixed_from_binary32(vertex.position.z);
                if (!x || !y || !z) {
                    usable = false;
                    break;
                }
                auto frame = mesh_frame;
                if (!submesh.skin_bones.empty() && vertex.bone_indices[0] < submesh.skin_bones.size()) {
                    frame = frame_of(static_cast<std::int64_t>(submesh.skin_bones[vertex.bone_indices[0]]));
                }
                auto point = frame ? sim::math::transform_point(frame.value(), Vec3{x.value(), y.value(), z.value()})
                                   : core::Result<Vec3>::failure(frame.error());
                if (!point) {
                    usable = false;
                    break;
                }
                placed.push_back(point.value());
            }
            if (!usable) continue;
            for (std::size_t index = 0; index + 2 < submesh.indices.size(); index += 3) {
                const auto a = submesh.indices[index];
                const auto b = submesh.indices[index + 1];
                const auto c = submesh.indices[index + 2];
                if (a >= placed.size() || b >= placed.size() || c >= placed.size()) continue;
                IndexedCollisionTriangles::Indices corners{};
                std::size_t corner = 0;
                std::array<Vec3, 3> points{placed[a], placed[b], placed[c]};
                // GDR-30: the hit test takes both faces of a triangle, so the order of its corners has no effect on play.
                if (rounded) std::sort(points.begin(), points.end(), [](const Vec3& left, const Vec3& right) {
                    return std::tuple(left.x.raw(), left.y.raw(), left.z.raw()) < std::tuple(right.x.raw(), right.y.raw(), right.z.raw());
                });
                for (const auto& point : points) {
                    const std::array key{point.x.raw(), point.y.raw(), point.z.raw()};
                    const auto [at, inserted] = vertex_index.try_emplace(key, static_cast<std::uint32_t>(vertices.size()));
                    if (inserted) vertices.push_back(point);
                    corners[corner++] = at->second;
                }
                triangles.push_back(corners);
            }
        }
        // Request compact immutable payloads after the builders' geometric growth.
        vertices.shrink_to_fit();
        triangles.shrink_to_fit();
        entry.triangles = IndexedCollisionTriangles(std::move(vertices), std::move(triangles));
        if (!entry.triangles.empty()) out.push_back(std::move(entry));
    }
}
} // namespace

void append_collision_meshes(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, const std::uint32_t hardpoint, std::vector<CollisionMesh>& out) {
    append_meshes(model, frames, base, hardpoint, out, [](const assets::Mesh& mesh) { return mesh.collidable; });
}

CollisionMesh dome_mesh(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames) {
    std::vector<CollisionMesh> found;
    append_meshes(model, frames, sim::math::identity_matrix(), no_index, found,
        [](const assets::Mesh& mesh) { return !mesh.collidable && core::iequals(mesh.name, "shield"); });
    return found.empty() ? CollisionMesh{} : std::move(found.front());
}

Vec3 translation(const sim::math::Mat3x4& frame) noexcept {
    return Vec3{frame.rows[0][3], frame.rows[1][3], frame.rows[2][3]};
}

namespace {
// WDP-01: the wanted bones' frames at each shown frame of a clip from `first`, in model space. A bone with a track (UA-14:
// track i drives bone i + 1) takes the track's sample (translation, rotation, scale) as its local frame, any other keeps its bind frame; frames compose root
// to bone in Q24 like the bind frames do. The binary32 samples go straight into the converter (the simulation boundary
// rule). Empty where the clip does not fit the skeleton (UA-14), or a sample or composition is not representable.
std::optional<std::vector<std::vector<sim::math::Mat3x4>>> clip_pose_frames(const assets::Model& model,
    const assets::Animation& clip, const std::vector<std::uint32_t>& wanted, const std::uint32_t first) {
    using sim::math::Mat3x4;
    const std::size_t count = model.bones.size();
    const bool rounded = rounded_model(model.source);
    if (!assets::clip_fits_skeleton(model, clip)) return std::nullopt;
    std::vector<const assets::AnimationTrack*> track_of_bone(count, nullptr);
    for (std::size_t index = 1; index < count; ++index) track_of_bone[index] = &clip.tracks[index - 1U];
    for (const auto bone : wanted) {
        if (bone >= count) return std::nullopt;
    }
    std::vector<std::vector<Mat3x4>> shown;
    for (std::uint32_t frame = first; frame < clip.playable_frame_count; ++frame) {
        std::vector<std::optional<Mat3x4>> world(count);
        bool failed = false;
        std::function<const Mat3x4*(std::size_t)> build = [&](const std::size_t index) -> const Mat3x4* {
            if (failed) return nullptr;
            if (world[index]) return &*world[index];
            const auto& bone = model.bones[index];
            Mat3x4 local;
            if (const auto* track = track_of_bone[index]; track != nullptr && frame < track->samples.size()) {
                const auto& sample = track->samples[frame];
                const auto qx = scene::fixed_from_binary32(sample.rotation.x);
                const auto qy = scene::fixed_from_binary32(sample.rotation.y);
                const auto qz = scene::fixed_from_binary32(sample.rotation.z);
                const auto qw = scene::fixed_from_binary32(sample.rotation.w);
                const auto tx = scene::fixed_from_binary32(sample.translation.x);
                const auto ty = scene::fixed_from_binary32(sample.translation.y);
                const auto tz = scene::fixed_from_binary32(sample.translation.z);
                const auto sx = scene::fixed_from_binary32(sample.scale.x);
                const auto sy = scene::fixed_from_binary32(sample.scale.y);
                const auto sz = scene::fixed_from_binary32(sample.scale.z);
                if (!qx || !qy || !qz || !qw || !tx || !ty || !tz || !sx || !sy || !sz) { failed = true; return nullptr; }
                const auto rotation = sim::math::normalize(sim::math::Quat{qx.value(), qy.value(), qz.value(), qw.value()});
                if (!rotation) { failed = true; return nullptr; }
                const auto matrix = sim::math::to_matrix(rotation.value(), Vec3{tx.value(), ty.value(), tz.value()});
                if (!matrix) { failed = true; return nullptr; }
                local = matrix.value();
                const std::array<Fixed, 3> scale{sx.value(), sy.value(), sz.value()};
                for (std::size_t column = 0; column < 3; ++column) {
                    for (std::size_t row = 0; row < 3; ++row) {
                        const auto scaled = sim::math::multiply(local.rows[row][column], scale[column]);
                        if (!scaled) { failed = true; return nullptr; }
                        local.rows[row][column] = scaled.value();
                    }
                }
            } else {
                for (std::size_t row = 0; row < 3; ++row) {
                    for (std::size_t column = 0; column < 4; ++column) {
                        const auto value = bone_value(bone, row, column, rounded);
                        if (!value) { failed = true; return nullptr; }
                        local.rows[row][column] = value.value();
                    }
                }
            }
            if (bone.parent < 0) {
                world[index] = local;
            } else {
                const auto* parent = build(static_cast<std::size_t>(bone.parent));
                if (parent == nullptr) return nullptr;
                const auto composed = sim::math::compose(*parent, local);
                if (!composed) { failed = true; return nullptr; }
                world[index] = composed.value();
            }
            return &*world[index];
        };
        std::vector<Mat3x4> placed_bones;
        for (const auto bone : wanted) {
            const auto* placed = build(bone);
            if (placed == nullptr) return std::nullopt;
            placed_bones.push_back(*placed);
        }
        shown.push_back(std::move(placed_bones));
    }
    return shown;
}
} // namespace

std::optional<std::vector<std::vector<Vec3>>> clip_pose_points(const assets::Model& model, const assets::Animation& clip,
    const std::vector<std::uint32_t>& wanted) {
    const auto shown = clip_pose_frames(model, clip, wanted, 0);
    if (!shown) return std::nullopt;
    std::vector<std::vector<Vec3>> points;
    points.reserve(shown->size());
    for (const auto& frame : *shown) {
        auto& row = points.emplace_back();
        for (const auto& bone : frame) row.push_back(translation(bone));
    }
    return points;
}

std::optional<std::vector<sim::math::Mat3x4>> clip_end_frames(const assets::Model& model, const assets::Animation& clip) {
    if (clip.playable_frame_count == 0) return std::nullopt;
    std::vector<std::uint32_t> every(model.bones.size());
    for (std::uint32_t bone = 0; bone < every.size(); ++bone) every[bone] = bone;
    auto shown = clip_pose_frames(model, clip, every, clip.playable_frame_count - 1U);
    if (!shown || shown->empty()) return std::nullopt;
    return std::move(shown->back());
}

std::array<Vec3, 3> axes(const sim::math::Mat3x4& frame) noexcept {
    const auto column = [&](const std::size_t index) {
        return Vec3{frame.rows[0][index], frame.rows[1][index], frame.rows[2][index]};
    };
    return {column(0), column(1), column(2)};
}

void load_priority_sets(const vfs::Vfs& filesystem, const std::vector<std::string>& wanted,
                        UnitTables& tables, Report& report) {
    // WTA-21: a plan may name any set of the registry, so data whose types name none loads them all the same. Only data without a
    // registry has nothing to load, and lacks nothing while no type asks for a set.
    if (wanted.empty() && !filesystem.stat(priority_registry)) return;
    auto registry = data::load_document(filesystem, priority_registry);
    if (!registry) {
        report.missing("TargetingPrioritySet", "file", std::string(priority_registry), registry.error().message);
        return;
    }
    record(report, registry.value());
    // #628: the registry is used whole; of its files, only the sets taken below.
    data::tag_trace::document(registry.value().root);
    std::map<std::string, data::XmlNode> sets;
    for (const auto& file : registry.value().root.children) {
        if (!iequals(file.name, "File")) continue;
        data::tag_trace::used(file);
        const auto path = data::registry_include_path(priority_registry, trim(file.raw_text));
        auto document = data::load_document(filesystem, path);
        if (!document) {
            report.missing("TargetingPrioritySet", "file", path, document.error().message);
            continue;
        }
        record(report, document.value());
        for (auto& set : document.value().root.children) {
            const auto name = attribute(set, "Name");
            if (!name) continue;
            if (sets.contains(lower(*name))) {
                report.note("TargetingPrioritySet", "Name", *name, "defined again in " + path + "; the later one is used");
            }
            sets.insert_or_assign(lower(*name), std::move(set));
        }
    }
    // WTA-21: the sets the types name come first (their indices stay), then every other set of the registry in name
    // order, so a plan's Set_Targeting_Priorities can name any of them.
    std::vector<std::string> order = wanted;
    for (const auto& entry : sets) {
        const std::string& key = entry.first;
        if (std::none_of(wanted.begin(), wanted.end(), [&key](const std::string& id) { return lower(id) == key; }))
            order.push_back(attribute(entry.second, "Name").value_or(key));
    }
    for (const auto& id : order) {
        const auto found = sets.find(lower(id));
        if (found == sets.end()) {
            report.missing("TargetingPrioritySet", "Name", id, "no Priority_Set with this name");
            continue;
        }
        const auto& node = found->second;
        data::tag_trace::object(node, id);
        TargetingPrioritySet set;
        set.id = attribute(node, "Name").value_or(id);
        const auto pairs = child_tokens(node, "Attack_Priorities");
        if (pairs.size() % 2 != 0) {
            report.missing(set.id, "Attack_Priorities", {}, "odd token count; expected category, weight pairs");
        }
        for (std::size_t index = 0; index + 1 < pairs.size(); index += 2) {
            const auto weight = row_real(report, set.id, "Attack_Priorities", pairs[index + 1]);
            // FoC tries the category enum, then the property enum, then takes an object type name.
            PriorityEntry entry{pairs[index], weight, PriorityMatch::type, 0};
            if (const auto category = enum_value(tables.categories, entry.name)) {
                entry.match = PriorityMatch::category;
                entry.bits = *category;
            } else if (const auto property = enum_value(tables.properties, entry.name)) {
                entry.match = PriorityMatch::property;
                entry.bits = *property;
            }
            set.attack_priorities.push_back(std::move(entry));
        }
        set.hard_point_priorities = hard_points(node, "Hard_Point_Priorities", set.id, report);
        set.hard_point_exclusions = hard_points(node, "Hard_Point_Exclusions", set.id, report);
        set.category_exclusions = mask_tokens(node, "Category_Exclusions");
        set.property_exclusions = mask_tokens(node, "Property_Exclusions");
        set.unit_exclusions = child_tokens(node, "Unit_Exclusions");
        set.category_exclusion_bits =
            enum_bits(tables.categories, set.category_exclusions, set.id, "Category_Exclusions", report);
        set.property_exclusion_bits =
            enum_bits(tables.properties, set.property_exclusions, set.id, "Property_Exclusions", report);
        tables.priority_sets.push_back(std::move(set));
    }
}

void load_constants(const vfs::Vfs& filesystem, const std::set<std::string>& damage_types,
                    const std::set<std::string>& armor_types, UnitTables& tables, Report& report) {
    auto document = data::load_document(filesystem, constants_path);
    if (!document) {
        report.missing("GameConstants", "file", std::string(constants_path), document.error().message);
        return;
    }
    record(report, document.value());
    const auto& root = document.value().root;
    data::tag_trace::document(root);
    const auto& constants_document = document.value().source; // the document names the file (no line)
    tables.constants_file = {constants_document.logical_path, constants_document.layer_id, 0};
    {
        bool placeholder_only = false;
        if (const auto* node = constant_node(root, "ShouldDisplayPredictionPaths", placeholder_only)) {
            tables.constants.prediction_paths = data::retail::boolean(node->raw_text).value_or(false); // AU-82
        }
    }
    {
        // PU-15, AU-80..82: the built-in default is on, and only an authored boolean changes it.
        bool placeholder_only = false;
        const auto* node = constant_node(root, "Pay_As_You_Go", placeholder_only);
        if (node != nullptr) data::tag_trace::used(node);
        tables.constants.pay_as_you_go = node == nullptr || data::retail::boolean(node->raw_text).value_or(true);
    }
    if (!tables.campaign_scene) {
        // PU-06: read by skirmish and multiplayer battles only.
        if (const auto constant = optional_constant(root, "Multiplayer_Losing_Team_Bonus_Credit_Percentage", report))
            tables.constants.losing_team_bonus = constant->value.value_or(Fixed{});
    }
    if (tables.domain == sim::tactical::BattleDomain::space) { // WGT-30
        if (const auto constant = optional_constant(root, "Tactical_Overrun_Multiple", report))
            tables.constants.overrun_multiple = constant->value;
        if (const auto constant = optional_constant(root, "Minimum_Tactical_Overrun_Time_In_Secs", report))
            tables.constants.overrun_seconds = constant->value;
        else
            report.note("GameConstants", "Minimum_Tactical_Overrun_Time_In_Secs", {},
                "WGM-93: no authored overrun time, using the built-in delay");
    }
    for (const auto space_tag : combat_scalars) {
        if (space_tag == "Under_Construction_Damage_Multiplier"
            && (tables.domain != sim::tactical::BattleDomain::space
                || std::none_of(tables.units.begin(), tables.units.end(), [](const auto& unit) { return unit.under_construction; })))
            continue; // WCC-41: no affected recipient in this content selection; preserve its identity.
        // WSQ-05: only the space craft idle reads it; land content keeps its identity.
        if ((space_tag == "SpaceIdleMovementSpeed" || space_tag == "SpacePathfindFrameDelayDelta"
             || space_tag == "SpaceStaticObstacleAvoidanceBonusDistance" || space_tag == "AI_SpaceThreatDecayStep"
             || space_tag == "OffMapCostPenalty" || space_tag == "Sensor_Jamming_Time")
            && tables.domain != sim::tactical::BattleDomain::space) continue;
        const auto tag = domain_variant(tables.domain, space_tag); // BF-2: land reads its own multipliers
        NamedConstant constant{std::string(tag), std::nullopt, {}};
        bool placeholder_only = false;
        const auto* node = constant_node(root, tag, placeholder_only);
        // WCC-41: the durability adapter reports an omitted construction scalar.
        if (tag == "Under_Construction_Damage_Multiplier" && node == nullptr) continue;
        if (tag == "Max_Build_Queue") {
            // PU-14 / AU-82: keep an omitted or placeholder default out of stock content identity.
            if (node == nullptr) continue;
            constant.text = trim(node->raw_text);
            constant.value = read_constant(tag, constant.text, ConstantKind::integer, report);
            tables.constants.scalars.push_back(std::move(constant));
            continue;
        }
        if (tag == "Stealth_Detection_Time") {
            // Keep an absent optional constant out of content identity (stock data authors none).
            if (node == nullptr) {
                if (placeholder_only) report.note("GameConstants", constant.tag, {}, "AU-80: empty or TBD constant; the built-in default stays");
                continue;
            }
            constant.text = trim(node->raw_text);
            constant.value = read_constant(tag, constant.text, ConstantKind::real, report);
            // DEV-46: the debug build applies no range check; a value outside [0, 3600] s is kept to the supported window.
            if (constant.value && (constant.value->raw() < 0 || constant.value->raw() > 3600 * Fixed::scale)) {
                const auto clamped = std::clamp<std::int64_t>(constant.value->raw(), 0, 3600 * Fixed::scale);
                report.note("GameConstants", constant.tag, constant.text,
                            "outside [0, 3600] seconds: kept to the supported window");
                constant.value = Fixed::from_raw(clamped);
            }
            tables.constants.scalars.push_back(std::move(constant));
            continue;
        }
        const bool optional_tag = tag == "MP_Default_Start_Tech_Level" || tag == "MP_Default_Max_Tech_Level"
            || tag == "Credit_Cap_Per_Planet" || tag == "Space_Station_Destruction_Forces_Retreat"
            || tag == "SpaceIdleMovementSpeed" || tag == "SpacePathfindFrameDelayDelta"
            || tag == "SpaceStaticObstacleAvoidanceBonusDistance" || tag == "AI_SpaceThreatDecayStep"
            || tag == "OffMapCostPenalty" || tag == "Sensor_Jamming_Time"; // WSQ-05: the debug build's initializer is 1
        if (node == nullptr && placeholder_only) {
            // AU-80/81: an empty or TBD constant changes nothing, so the built-in default stays (a note, no refusal row).
            report.note("GameConstants", constant.tag, {}, "AU-80: empty or TBD constant; the built-in default stays");
            if (!optional_tag) tables.constants.scalars.push_back(std::move(constant));
            continue;
        }
        if (node == nullptr && optional_tag) continue;
        if (node == nullptr) {
            report.missing("GameConstants", constant.tag, {}, "required constant is absent");
        } else {
            constant.text = trim(node->raw_text);
            constant.value = read_constant(tag, constant.text, constant_kind(tag), report);
        }
        tables.constants.scalars.push_back(std::move(constant));
    }
    if (tables.campaign_scene && tables.domain == sim::tactical::BattleDomain::space) {
        // WHZ-40: kept outside `scalars`, whose encoding every skirmish and multiplayer campaign battle shares.
        if (const auto constant = optional_constant(root, "Space_Capture_Allowed_Countdown_Seconds", report))
            tables.constants.space_capture_countdown = constant->value;
    }
    if (tables.domain == sim::tactical::BattleDomain::land) {
        // WLAN-03/06: retain authored presentation constants separately from simulation identity.
        for (const auto tag : {"WalkAnimationCutoff", "MoveBlendTime", "CrouchMoveBlendTime",
                 "TeamMoveBlendTime", "TeamCrouchMoveBlendTime", "InfantryTurnBlendTime",
                 "IdleWalkBlendTime", "CrouchIdleWalkBlendTime"}) {
            if (auto constant = optional_constant(root, tag, report)) tables.land_animation_constants.push_back(std::move(*constant));
        }
        for (const auto tag : land_formation_scalars) {
            if (auto constant = optional_constant(root, tag, report)) tables.constants.scalars.push_back(std::move(*constant));
            else if (tag == "XYExpansionDistanceLand")
                report.note("GameConstants", std::string(tag), {}, "LR6-18: absent expansion uses the land reset value");
        }
        for (const auto tag : land_garrison_scalars) {
            // The debug build applies no sign check: a negative multiplier is kept as authored for the land consumer.
            if (auto constant = optional_constant(root, tag, report)) tables.constants.scalars.push_back(std::move(*constant));
        }
        for (const auto tag : land_ability_scalars) {
            if (auto constant = optional_constant(root, tag, report)) tables.constants.scalars.push_back(std::move(*constant));
        }
        for (const auto tag : land_shield_scalars) {
            if (auto constant = optional_constant(root, tag, report)) tables.constants.scalars.push_back(std::move(*constant));
        }
    }
    // #9052: each read scalar's authored node, for the motion notes (diagnostic provenance only).
    for (const auto& constant : tables.constants.scalars) {
        bool placeholder_only = false;
        if (const auto* node = constant_node(root, constant.tag, placeholder_only))
            tables.constant_sources.push_back({constant.tag, authored_source(node->source)});
    }
    std::set<std::pair<std::string, std::string>> present;
    const auto row_value = [&](const std::string_view tag, const std::string_view token) {
        return row_real(report, "GameConstants", tag, token);
    };
    for (const auto& child : root.children) {
        // WGCH-65: preserve category mappings separately for each tactical mode.
        if (iequals(child.name, "Default_Bounty_By_Category_MP")
            || ((tables.campaign_scene || tables.domain == sim::tactical::BattleDomain::land)
                && iequals(child.name, "Default_Bounty_By_Category_SP"))) {
            data::tag_trace::used(child);
            const auto row = tokens(child.raw_text);
            if (row.size() != 2) { report.missing("GameConstants", child.name, child.raw_text, "expected category and value"); continue; }
            const auto category = enum_value(tables.categories, row[0]);
            const auto value = row_value(child.name, row[1]);
            if (!category) { report.missing("GameConstants", child.name, child.raw_text, "unknown category"); continue; }
            auto& list = iequals(child.name, "Default_Bounty_By_Category_MP") ? tables.constants.bounty_mp : tables.constants.bounty_sp;
            const auto prior = std::find_if(list.begin(), list.end(), [&](const auto& entry) { return entry.category == *category; });
            if (prior == list.end()) list.push_back({*category, value}); else prior->value = value;
            continue;
        }
        if (!iequals(child.name, "Damage_To_Armor_Mod")) continue;
        data::tag_trace::used(child);
        const auto row = tokens(child.raw_text);
        if (row.size() != 3) continue;
        const auto damage = lower(row[0]);
        const auto armor = lower(row[1]);
        if (!damage_types.contains(damage) || !armor_types.contains(armor)) continue;
        const auto value = row_value("Damage_To_Armor_Mod", row[2]);
        if (!present.insert({damage, armor}).second) {
            report.note("GameConstants", "Damage_To_Armor_Mod", row[0] + ", " + row[1],
                        "row authored again; both rows are kept in file order");
        }
        tables.constants.damage_to_armor.push_back({row[0], row[1], value});
    }
    for (const auto& damage : damage_types) {
        for (const auto& armor : armor_types) {
            if (!present.contains({damage, armor})) {
                report.note("GameConstants", "Damage_To_Armor_Mod", damage + ", " + armor,
                            "no row for this fleet pair; it multiplies by 1 (space-damage DG-12)");
            }
        }
    }
}

std::optional<Fixed> clip_frames_per_second(const assets::Animation& clip) {
    const auto converted = scene::fixed_from_binary32(clip.frames_per_second);
    if (!converted) return std::nullopt;
    const auto raw = converted.value().raw();
    const auto whole = raw / Fixed::scale;
    const auto remainder = raw % Fixed::scale;
    const auto scaled_remainder = remainder * 1000;
    const auto rounded = (scaled_remainder + (remainder < 0 ? -Fixed::scale / 2 : Fixed::scale / 2)) / Fixed::scale;
    const auto ratio = Fixed::from_ratio(whole * 1000 + rounded, 1000);
    if (!ratio) return std::nullopt;
    return ratio.value();
}

// The model's collision bounds in the bind pose (the debug build's object-space bounds
// recalculation, research E71-18): each collidable mesh's box moved by its bone's frame (the
// centre transformed, each half extent the absolute row sums), united with the attached models'
// box (#10434); the X and Y half extents of the union. With neither, the box is +-1.
std::optional<CollisionPlanBox> collision_plan_box(const assets::Model& model,
    const std::vector<sim::math::Mat3x4>& frames, const std::optional<CollisionBounds>& attached) {
    namespace math = sim::math;
    const Fixed one = Fixed::from_raw(Fixed::scale);
    std::optional<std::array<Fixed, 4>> box; // low x, low y, high x, high y
    for (const auto& mesh : model.meshes) {
        if (!mesh.collidable) continue;
        // The binary32 bounds go straight into the converter (the simulation boundary rule).
        const std::array<core::Result<Fixed>, 6> read{scene::fixed_from_binary32(mesh.bounds_min.x),
            scene::fixed_from_binary32(mesh.bounds_min.y), scene::fixed_from_binary32(mesh.bounds_min.z),
            scene::fixed_from_binary32(mesh.bounds_max.x), scene::fixed_from_binary32(mesh.bounds_max.y),
            scene::fixed_from_binary32(mesh.bounds_max.z)};
        std::array<Fixed, 3> low{};
        std::array<Fixed, 3> high{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!read[axis] || !read[axis + 3]) return std::nullopt;
            low[axis] = read[axis].value();
            high[axis] = read[axis + 3].value();
        }
        math::Mat3x4 frame = math::identity_matrix();
        if (mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < frames.size()) {
            frame = frames[static_cast<std::size_t>(mesh.bone)];
        }
        math::Vec3 centre{};
        std::array<Fixed, 3> half{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const Fixed sum = Fixed::from_raw(low[axis].raw() / 2 + high[axis].raw() / 2);
            (axis == 0 ? centre.x : axis == 1 ? centre.y : centre.z) = sum;
            half[axis] = Fixed::from_raw(high[axis].raw() / 2 - low[axis].raw() / 2);
        }
        auto moved = math::transform_point(frame, centre);
        if (!moved) return std::nullopt;
        std::array<Fixed, 4> mesh_box{}; // low x, low y, high x, high y
        for (std::size_t row = 0; row < 2; ++row) {
            Fixed reach{};
            for (std::size_t column = 0; column < 3; ++column) {
                const Fixed m = frame.rows[row][column];
                auto term = math::multiply(m.raw() < 0 ? Fixed::from_raw(-m.raw()) : m, half[column]);
                if (!term) return std::nullopt;
                auto sum = math::add(reach, term.value());
                if (!sum) return std::nullopt;
                reach = sum.value();
            }
            const Fixed at = row == 0 ? moved.value().x : moved.value().y;
            mesh_box[row] = Fixed::from_raw(at.raw() - reach.raw());
            mesh_box[row + 2] = Fixed::from_raw(at.raw() + reach.raw());
        }
        // The first mesh's box starts the union on both axes; later meshes widen it.
        if (!box) {
            box = mesh_box;
            continue;
        }
        auto& b = *box;
        for (std::size_t row = 0; row < 2; ++row) {
            b[row] = std::min(b[row], mesh_box[row]);
            b[row + 2] = std::max(b[row + 2], mesh_box[row + 2]);
        }
    }
    if (attached) {
        const std::array<Fixed, 4> added{attached->min.x, attached->min.y, attached->max.x, attached->max.y};
        if (!box) box = added;
        for (std::size_t row = 0; row < 2; ++row) {
            (*box)[row] = std::min((*box)[row], added[row]);
            (*box)[row + 2] = std::max((*box)[row + 2], added[row + 2]);
        }
    }
    if (!box) return CollisionPlanBox{one, one, {}, {}};
    const auto& b = *box;
    return CollisionPlanBox{Fixed::from_raw(b[2].raw() / 2 - b[0].raw() / 2), Fixed::from_raw(b[3].raw() / 2 - b[1].raw() / 2),
        Fixed::from_raw(b[2].raw() / 2 + b[0].raw() / 2), Fixed::from_raw(b[3].raw() / 2 + b[1].raw() / 2)};
}

std::optional<std::pair<Fixed, Fixed>> collision_half_extents(const assets::Model& model,
    const std::vector<sim::math::Mat3x4>& frames, const std::optional<CollisionBounds>& attached) {
    const auto box = collision_plan_box(model, frames, attached);
    if (!box) return std::nullopt;
    return std::pair{box->half_x, box->half_y};
}

} // namespace eawr::units::detail

namespace eawr::units {

core::Result<CollisionBounds> prepare_galactic_collision_bounds(const assets::Model& model) {
    const auto fail = [&](const std::string& message) {
        core::Diagnostic error; error.code = std::string(diagnostic_codes::bone_frame);
        error.message = message; error.logical_path = model.source.logical_path;
        return core::Result<CollisionBounds>::failure(std::move(error));
    };
    auto frames = bind_frames(model);
    if (!frames) return core::Result<CollisionBounds>::failure(frames.error());
    bool any = false;
    for (const auto& mesh : model.meshes) {
        if (!mesh.collidable) continue;
        any = true;
        if (mesh.bone < -1 || (mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) >= frames.value().size()))
            return fail("galactic collision mesh names a missing bone");
        const auto x0 = scene::fixed_from_binary32(mesh.bounds_min.x), y0 = scene::fixed_from_binary32(mesh.bounds_min.y),
            z0 = scene::fixed_from_binary32(mesh.bounds_min.z), x1 = scene::fixed_from_binary32(mesh.bounds_max.x),
            y1 = scene::fixed_from_binary32(mesh.bounds_max.y), z1 = scene::fixed_from_binary32(mesh.bounds_max.z);
        if (!x0 || !y0 || !z0 || !x1 || !y1 || !z1 || x0.value() > x1.value() || y0.value() > y1.value() || z0.value() > z1.value())
            return fail("galactic collision mesh has unrepresentable or reversed bounds");
        const auto frame = mesh.bone < 0 ? sim::math::identity_matrix() : frames.value()[static_cast<std::size_t>(mesh.bone)];
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 local{corner & 1 ? x1.value() : x0.value(), corner & 2 ? y1.value() : y0.value(),
                corner & 4 ? z1.value() : z0.value()};
            if (!sim::math::transform_point(frame, local)) return fail("galactic collision mesh reference pose overflows Q24");
        }
    }
    if (any) {
        const auto bounds = detail::collision_bounds(model, frames.value());
        if (!bounds) return fail("galactic collision bounds unexpectedly empty");
        return core::Result<CollisionBounds>::success(*bounds);
    }
    const auto one = Fixed::from_raw(Fixed::scale), minus_one = Fixed::from_raw(-Fixed::scale);
    return core::Result<CollisionBounds>::success({{minus_one, minus_one, minus_one}, {one, one, one}});
}

core::Result<std::vector<sim::math::Mat3x4>> bind_frames(const assets::Model& model) {
    core::load_profile::Scope frames_scope(core::load_profile::Phase::bind_frames);
    const core::load_profile::ModelScope frames_timer(model.source.logical_path, core::load_profile::ModelField::bind);
    const auto failure = [&](std::string message) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::bone_frame);
        diagnostic.message = std::move(message) + " in " + model.source.logical_path;
        return diagnostic;
    };
    const std::size_t count = model.bones.size();
    const bool rounded = detail::rounded_model(model.source);
    std::vector<std::optional<sim::math::Mat3x4>> frames(count);
    std::vector<bool> visiting(count, false);
    std::function<std::optional<core::Diagnostic>(std::size_t)> build = [&](const std::size_t index)
        -> std::optional<core::Diagnostic> {
        if (frames[index]) return std::nullopt;
        if (visiting[index]) return failure("bone hierarchy cycle");
        visiting[index] = true;
        const auto& bone = model.bones[index];
        sim::math::Mat3x4 local;
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0; column < 4; ++column) {
                auto value = detail::bone_value(bone, row, column, rounded);
                if (!value) return failure("bone " + bone.name + " transform is not representable in Q24");
                local.rows[row][column] = value.value();
            }
        }
        if (bone.parent < 0) {
            frames[index] = local;
        } else {
            const auto parent = static_cast<std::size_t>(bone.parent);
            if (parent >= count) return failure("bone " + bone.name + " names a missing parent");
            if (auto error = build(parent)) return error;
            auto composed = sim::math::compose(*frames[parent], local);
            if (!composed) return failure("bone " + bone.name + " frame overflows Q24");
            frames[index] = composed.value();
        }
        visiting[index] = false;
        return std::nullopt;
    };
    std::vector<sim::math::Mat3x4> result;
    result.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        if (auto error = build(index)) return core::Result<std::vector<sim::math::Mat3x4>>::failure(std::move(*error));
        result.push_back(*frames[index]);
    }
    return core::Result<std::vector<sim::math::Mat3x4>>::success(std::move(result));
}

} // namespace eawr::units
