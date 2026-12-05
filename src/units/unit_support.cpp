#include "unit_internal.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/text.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/scene/scene.hpp"

#include <algorithm>
#include <charconv>
#include <cassert>
#include <cstddef>
#include <functional>
#include <iterator>
#include <system_error>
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

[[nodiscard]] const data::XmlNode* last_child(const data::XmlNode& node, const std::string_view name) {
    const data::XmlNode* result = nullptr;
    for (const auto& child : node.children) {
        if (iequals(child.name, name)) result = &child;
    }
    data::tag_trace::used(result);
    return result;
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
};

// LMF-02..LMF-05: the game constants a land group move reads (docs/behaviour/walks/land-pathing.md). Land tables only, and
// optional: a table without them keeps one destination per squad.
constexpr std::string_view land_formation_scalars[] = {
    "Max_Formation_Area", "VehicleFormationRecruitmentDistance", "InfantryFormationRecruitmentDistance",
    "BetweenFormationSpacing", "Destination_Collision_Query_Extension",
    "MinimumStoppedVsStoppedOverlapCoefficient", "CloseEnoughAngleForMoveStart",
};

// LC-102: the factor an occupant's weapon ranges grow by while it is inside a garrison structure. Land tables only; an
// unauthored constant leaves occupants at their ordinary range.
constexpr std::string_view land_garrison_scalars[] = {"Garrisoned_Max_Attack_Distance_Multiplier"};

// WLAB-08: how long a Force-disabled unit stays disabled after a carrier last reached it (seconds). Land tables only; any
// decimal is kept (the rule clamps a value under 0.1 s to 0), and an unauthored constant leaves the stock window.
// WLAB-13: the factor a formation row layout multiplies member spacing by while SPREAD_OUT is on; an unauthored constant
// leaves the spacing as it is.
constexpr std::string_view land_ability_scalars[] = {"Force_Ability_Disable_Time", "Spread_Out_Spacing_Coefficient"};

// The scalar constants FoC's database map reads as integers (engine-tags game-constants rows typed signed or
// unsigned integer): the C `atoi` of the text with no range or sign check (#4992).
constexpr std::string_view integer_constants[] = {
    "SpacePathfindMaxExpansions", "SpacePathingTries", "SpaceObjectTrackingInterval", "SpaceObjectTrackingTreeCount",
    "MovementReevaluationFrameCount", "MaxWaypointsPerPath", "MP_Default_Credits", "MP_Default_Start_Tech_Level",
    "MP_Default_Max_Tech_Level", "SpacePathfindFrameDelayDelta",
};

constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
constexpr std::string_view priority_registry = "data/xml/targetingprioritysetfiles.xml";
constexpr std::string_view category_enum_path = "data/xml/enum/gameobjectcategorytype.xml";
constexpr std::string_view property_enum_path = "data/xml/enum/gameobjectpropertiestype.xml";

// The names Hard_Point_Priorities and Hard_Point_Exclusions accept (FoC's hardpoint-type
// converter for priority sets), matched without case.
constexpr std::string_view hard_point_names[] = {"Engine", "Shield_Generator", "Gravity_Well", "Fighter_Bay",
    "Tractor_Beam", "Weapon_Laser", "Weapon_Missile", "Weapon_Torpedo", "Weapon_Ion_Cannon", "Weapon_Mass_Driver",
    "Weapon_Special", "Dummy_Art"};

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

std::optional<bool> canonical_boolean(const std::string_view text) {
    const std::string value = lower(trim(text));
    if (value == "yes" || value == "true" || value == "1") return true;
    if (value == "no" || value == "false" || value == "0") return false;
    return std::nullopt;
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

std::string Object::text(const std::string_view tag) {
    const auto* node = single(tag);
    return node == nullptr ? std::string{} : trim(node->raw_text);
}

std::optional<Fixed> Object::fixed(const std::string_view tag, Report& report, const bool required) {
    const auto* node = single(tag);
    if (node == nullptr) {
        if (required) report.missing(effective.object_id, std::string(tag), {}, "required tag is absent");
        return std::nullopt;
    }
    auto value = number(node->raw_text);
    if (!value) report.missing(effective.object_id, std::string(tag), trim(node->raw_text), "not a decimal in Q24 range");
    return value;
}

std::optional<Fixed> Object::retail_float(const std::string_view tag, Report& report) {
    const auto* node = single(tag);
    if (node == nullptr) return std::nullopt;
    const auto value = data::retail::float_value(node->raw_text);
    if (!value) return std::nullopt;
    if (!value->exact) report.note(effective.object_id, std::string(tag), trim(node->raw_text), "read as the retail float parse does (LSL-P1)");
    return value->value;
}

std::optional<std::int32_t> Object::integer(const std::string_view tag, Report& report, const bool required) {
    const auto* node = single(tag);
    if (node == nullptr) {
        if (required) report.missing(effective.object_id, std::string(tag), {}, "required tag is absent");
        return std::nullopt;
    }
    return read_integer(node->raw_text, report, effective.object_id, tag);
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
            report.note(effective.object_id, std::string(tag), layer->id,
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
    auto resolved = catalog.resolve(id, category);
    if (!resolved) {
        report.missing(std::string(owner), std::string(field), std::string(id), resolved.error().message);
        return std::nullopt;
    }
    Object result{std::move(resolved).value(), {}, {}};
    for (const auto& name : result.effective.chain) {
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

std::optional<CollisionBounds> collision_bounds(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames, const bool model_box) {
    std::optional<CollisionBounds> result;
    for (const auto& mesh : model.meshes) {
        // FD-10: an authored model box wins over triangle collision, independently of its mask.
        if (model_box ? !iequals(mesh.name, "COLLISIONBOX") : !mesh.collidable) continue;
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
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 local{(corner & 1) != 0 ? high.value() : low.value(), (corner & 2) != 0 ? high_y.value() : low_y.value(),
                (corner & 4) != 0 ? high_z.value() : low_z.value()};
            const auto placed = sim::math::transform_point(frame, local);
            if (!placed) continue;
            const auto& point = placed.value();
            if (!result) {
                result = CollisionBounds{point, point};
                continue;
            }
            result->min = {std::min(result->min.x, point.x), std::min(result->min.y, point.y), std::min(result->min.z, point.z)};
            result->max = {std::max(result->max.x, point.x), std::max(result->max.y, point.y), std::max(result->max.z, point.z)};
        }
        if (model_box) break; // FD-10: the first authored named sub-object supplies the box
    }
    return result;
}

void append_collision_meshes(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, const std::uint32_t hardpoint, std::vector<CollisionMesh>& out) {
    for (const auto& mesh : model.meshes) {
        if (!mesh.collidable) continue;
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
                for (const auto source_index : {a, b, c}) {
                    const auto& point = placed[source_index];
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

Vec3 translation(const sim::math::Mat3x4& frame) noexcept {
    return Vec3{frame.rows[0][3], frame.rows[1][3], frame.rows[2][3]};
}

// WDP-01: where the wanted bones stand at each shown frame of a clip, in model space. A bone with a track takes the
// track's sample (translation, rotation, scale) as its local frame, any other keeps its bind frame; frames compose root
// to bone in Q24 like the bind frames do. The binary32 samples go straight into the converter (the simulation boundary
// rule). Empty where a track names the wrong bone, or a sample or composition is not representable.
std::optional<std::vector<std::vector<Vec3>>> clip_pose_points(const assets::Model& model, const assets::Animation& clip,
    const std::vector<std::uint32_t>& wanted) {
    using sim::math::Mat3x4;
    const std::size_t count = model.bones.size();
    std::vector<const assets::AnimationTrack*> track_of_bone(count, nullptr);
    for (const auto& track : clip.tracks) {
        if (track.bone_index < count && track.bone_name == model.bones[track.bone_index].name)
            track_of_bone[track.bone_index] = &track;
    }
    for (const auto bone : wanted) {
        if (bone >= count) return std::nullopt;
    }
    std::vector<std::vector<Vec3>> shown;
    for (std::uint32_t frame = 0; frame < clip.playable_frame_count; ++frame) {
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
                        const auto value = scene::fixed_from_binary32(bone.relative_transform[row * 4 + column]);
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
        std::vector<Vec3> points;
        for (const auto bone : wanted) {
            const auto* placed = build(bone);
            if (placed == nullptr) return std::nullopt;
            points.push_back(translation(*placed));
        }
        shown.push_back(std::move(points));
    }
    return shown;
}

std::array<Vec3, 3> axes(const sim::math::Mat3x4& frame) noexcept {
    const auto column = [&](const std::size_t index) {
        return Vec3{frame.rows[0][index], frame.rows[1][index], frame.rows[2][index]};
    };
    return {column(0), column(1), column(2)};
}

void load_priority_sets(const vfs::Vfs& filesystem, const std::vector<std::string>& wanted,
                        UnitTables& tables, Report& report) {
    if (wanted.empty()) return;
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
            const auto weight = number(pairs[index + 1]);
            if (!weight) {
                report.missing(set.id, "Attack_Priorities", pairs[index + 1], "weight is not a decimal");
                continue;
            }
            // FoC tries the category enum, then the property enum, then takes an object type name.
            PriorityEntry entry{pairs[index], *weight, PriorityMatch::type, 0};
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
    if (const auto* node = last_child(root, "ShouldDisplayPredictionPaths")) {
        const auto text = lower(trim(node->raw_text));
        tables.constants.prediction_paths = text == "yes" || text == "true" || text == "1";
    }
    for (const auto space_tag : combat_scalars) {
        if (space_tag == "Under_Construction_Damage_Multiplier"
            && (tables.domain != sim::tactical::BattleDomain::space
                || std::none_of(tables.units.begin(), tables.units.end(), [](const auto& unit) { return unit.under_construction; })))
            continue; // WCC-41: no affected recipient in this content selection; preserve its identity.
        // WSQ-05: only the space craft idle reads it; land content keeps its identity.
        if ((space_tag == "SpaceIdleMovementSpeed" || space_tag == "SpacePathfindFrameDelayDelta"
             || space_tag == "SpaceStaticObstacleAvoidanceBonusDistance")
            && tables.domain != sim::tactical::BattleDomain::space) continue;
        const auto tag = domain_variant(tables.domain, space_tag); // BF-2: land reads its own multipliers
        NamedConstant constant{std::string(tag), std::nullopt, {}};
        const auto* node = last_child(root, tag);
        // WCC-41: the durability adapter reports an omitted construction scalar.
        if (tag == "Under_Construction_Damage_Multiplier" && node == nullptr) continue;
        if (tag == "Max_Build_Queue") {
            // PU-14 / AU-82: keep an omitted or placeholder default out of stock content identity.
            if (node == nullptr || data::retail::is_placeholder(node->raw_text)) continue;
            constant.text = trim(node->raw_text);
            constant.value = Fixed::from_raw(static_cast<std::int64_t>(data::retail::integer_constant(constant.text)) * Fixed::scale);
            tables.constants.scalars.push_back(std::move(constant));
            continue;
        }
        if (tag == "Stealth_Detection_Time") {
            // Keep an absent optional constant out of content identity (stock data authors none).
            if (node == nullptr) continue;
            constant.text = trim(node->raw_text);
            constant.value = number(constant.text);
            if (!constant.value || constant.value->raw() < 0
                || constant.value->raw() > 3600 * Fixed::scale) {
                report.missing("GameConstants", constant.tag, constant.text, "not a decimal in [0, 3600] seconds");
                continue;
            }
            tables.constants.scalars.push_back(std::move(constant));
            continue;
        }
        if (node == nullptr && (tag == "MP_Default_Start_Tech_Level" || tag == "MP_Default_Max_Tech_Level"
            || tag == "Credit_Cap_Per_Planet" || tag == "Space_Station_Destruction_Forces_Retreat"
            || tag == "SpaceIdleMovementSpeed" || tag == "SpacePathfindFrameDelayDelta"
            || tag == "SpaceStaticObstacleAvoidanceBonusDistance")) continue; // WSQ-05: optional; the debug build's initializer is 1
        if (node == nullptr) {
            report.missing("GameConstants", constant.tag, {}, "required constant is absent");
        } else {
            constant.text = trim(node->raw_text);
            if (const auto flag = canonical_boolean(constant.text)) {
                constant.value = Fixed::from_raw(*flag ? Fixed::scale : 0);
            } else if (constant.text.find(',') != std::string::npos) {
                // A list constant keeps only its text; each value must be a decimal.
                const auto values = tokens(constant.text);
                if (values.empty() || !std::all_of(values.begin(), values.end(),
                        [](const std::string& value) { return number(value).has_value(); })) {
                    report.missing("GameConstants", constant.tag, constant.text, "not a list of decimals");
                }
            } else if (std::find(std::begin(integer_constants), std::end(integer_constants), tag) != std::end(integer_constants)
                       && !data::retail::is_placeholder(constant.text)) {
                const auto integer = data::retail::integer_constant(constant.text);
                constant.value = Fixed::from_raw(static_cast<std::int64_t>(integer) * Fixed::scale);
            } else {
                constant.value = number(constant.text);
            }
            if (!constant.value && constant.text.find(',') == std::string::npos) {
                report.missing("GameConstants", constant.tag, constant.text, "not a decimal or boolean");
            }
        }
        tables.constants.scalars.push_back(std::move(constant));
    }
    if (tables.domain == sim::tactical::BattleDomain::land) {
        // WLAN-03/06: retain authored presentation constants separately from simulation identity.
        for (const auto tag : {"WalkAnimationCutoff", "MoveBlendTime", "CrouchMoveBlendTime",
                 "TeamMoveBlendTime", "TeamCrouchMoveBlendTime", "InfantryTurnBlendTime",
                 "IdleWalkBlendTime", "CrouchIdleWalkBlendTime"}) {
            const auto* node = last_child(root, tag);
            if (node == nullptr) continue;
            NamedConstant constant{std::string(tag), std::nullopt, trim(node->raw_text)};
            constant.value = number(constant.text);
            if (!constant.value) {
                report.missing("GameConstants", constant.tag, constant.text, "not a decimal");
                continue;
            }
            tables.land_animation_constants.push_back(std::move(constant));
        }
        for (const auto tag : land_formation_scalars) {
            const auto* node = last_child(root, tag);
            if (node == nullptr) continue;
            NamedConstant constant{std::string(tag), std::nullopt, trim(node->raw_text)};
            if (const auto flag = canonical_boolean(constant.text)) constant.value = Fixed::from_raw(*flag ? Fixed::scale : 0);
            else constant.value = number(constant.text);
            if (!constant.value) { report.missing("GameConstants", constant.tag, constant.text, "not a decimal or boolean"); continue; }
            tables.constants.scalars.push_back(std::move(constant));
        }
        for (const auto tag : land_garrison_scalars) {
            const auto* node = last_child(root, tag);
            if (node == nullptr) continue;
            NamedConstant constant{std::string(tag), std::nullopt, trim(node->raw_text)};
            constant.value = number(constant.text);
            if (!constant.value || constant.value->raw() < 0) {
                report.missing("GameConstants", constant.tag, constant.text, "not a non-negative decimal");
                continue;
            }
            tables.constants.scalars.push_back(std::move(constant));
        }
        for (const auto tag : land_ability_scalars) {
            const auto* node = last_child(root, tag);
            if (node == nullptr) continue;
            NamedConstant constant{std::string(tag), std::nullopt, trim(node->raw_text)};
            constant.value = number(constant.text);
            if (!constant.value) { report.missing("GameConstants", constant.tag, constant.text, "not a decimal"); continue; }
            tables.constants.scalars.push_back(std::move(constant));
        }
    }
    // #9052: each read scalar's authored node, for the motion notes (diagnostic provenance only).
    for (const auto& constant : tables.constants.scalars)
        if (const auto* node = last_child(root, constant.tag))
            tables.constant_sources.push_back({constant.tag, authored_source(node->source)});
    std::set<std::pair<std::string, std::string>> present;
    for (const auto& child : root.children) {
        // WGCH-65: preserve category mappings separately for each tactical mode.
        if (tables.campaign_scene && (iequals(child.name, "Default_Bounty_By_Category_SP") || iequals(child.name, "Default_Bounty_By_Category_MP"))) {
            data::tag_trace::used(child);
            const auto row = tokens(child.raw_text);
            if (row.size() != 2) { report.missing("GameConstants", child.name, child.raw_text, "expected category and value"); continue; }
            const auto category = enum_value(tables.categories, row[0]);
            const auto value = number(row[1]);
            if (!category || !value) { report.missing("GameConstants", child.name, child.raw_text, "invalid category or decimal"); continue; }
            auto& list = iequals(child.name, "Default_Bounty_By_Category_MP") ? tables.constants.bounty_mp : tables.constants.bounty_sp;
            const auto prior = std::find_if(list.begin(), list.end(), [&](const auto& entry) { return entry.category == *category; });
            if (prior == list.end()) list.push_back({*category, *value}); else prior->value = *value;
            continue;
        }
        if (!iequals(child.name, "Damage_To_Armor_Mod")) continue;
        data::tag_trace::used(child);
        const auto row = tokens(child.raw_text);
        if (row.size() != 3) continue;
        const auto damage = lower(row[0]);
        const auto armor = lower(row[1]);
        if (!damage_types.contains(damage) || !armor_types.contains(armor)) continue;
        const auto value = number(row[2]);
        if (!value) {
            report.missing("GameConstants", "Damage_To_Armor_Mod", row[0] + ", " + row[1], "multiplier is not a decimal");
            continue;
        }
        if (!present.insert({damage, armor}).second) {
            report.note("GameConstants", "Damage_To_Armor_Mod", row[0] + ", " + row[1],
                        "row authored again; both rows are kept in file order");
        }
        tables.constants.damage_to_armor.push_back({row[0], row[1], *value});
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
// centre transformed, each half extent the absolute row sums), united; the X and Y half
// extents of the union. A model without a collidable mesh has the box +-1.
std::optional<std::pair<Fixed, Fixed>> collision_half_extents(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames) {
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
    if (!box) return std::pair{one, one};
    const auto& b = *box;
    return std::pair{Fixed::from_raw(b[2].raw() / 2 - b[0].raw() / 2), Fixed::from_raw(b[3].raw() / 2 - b[1].raw() / 2)};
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
                auto value = scene::fixed_from_binary32(bone.relative_transform[row * 4 + column]);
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
