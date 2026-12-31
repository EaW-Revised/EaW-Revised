#pragma once

#include "eawr/units/domain_tags.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/tactical/frame_time.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eawr::assets { struct Animation; struct AnimationSample; }

namespace eawr::units::detail {

[[nodiscard]] std::string trim(std::string_view value);

// AV-05 / WWP-21: the same scaled geometry for movement and combat, with no layer gate. The footprint carries the
// pair form of the hard extents; bow_extent and beam_extent are the single-axis form (AT-10), deployed_bow and
// deployed_beam that form of a deployed unit (A-07; absent = the ordinary value).
struct SpaceGeometry {
    sim::tactical::Footprint footprint;
    Fixed bow_extent{};
    Fixed beam_extent{};
    std::optional<sim::math::Vec2> original_extents{};
    std::optional<Fixed> deployed_bow{};
    std::optional<Fixed> deployed_beam{};
};
[[nodiscard]] core::Result<SpaceGeometry> space_footprint(const std::string& id,
    const std::optional<Fixed>& scale_factor, const SpaceFootprint& data, core::LoadNoteBuffer& load_notes, bool route);

// #71: the X and Y half extents of a model's collision bounds in the bind pose, before
// Scale_Factor (research E71-18). `attached` is the box of the hardpoints' attached models in model space
// (add_attached_bounds): the original reads the extents from the same model box (#10434). +-1 without a
// collidable mesh or an attached box. Converts the ALO's binary32 bounds here, in the units converter file.
// The plan box of a model's collision meshes in model axes; without any, one unit either side of the position.
struct CollisionPlanBox { Fixed half_x, half_y, centre_x, centre_y; };
[[nodiscard]] std::optional<CollisionPlanBox> collision_plan_box(const assets::Model& model,
    const std::vector<sim::math::Mat3x4>& frames, const std::optional<CollisionBounds>& attached = std::nullopt);
[[nodiscard]] std::optional<std::pair<Fixed, Fixed>> collision_half_extents(const assets::Model& model,
    const std::vector<sim::math::Mat3x4>& frames, const std::optional<CollisionBounds>& attached = std::nullopt);
[[nodiscard]] std::optional<Fixed> clip_frames_per_second(const assets::Animation& clip);
// WDP-01: where the wanted bones stand at each shown frame of a clip (model space); converts the clip's binary32 here.
[[nodiscard]] std::optional<std::vector<std::vector<Vec3>>> clip_pose_points(const assets::Model& model,
    const assets::Animation& clip, const std::vector<std::uint32_t>& wanted);
// WDP-07: the frames of every bone on the clip's last shown frame.
[[nodiscard]] std::optional<std::vector<sim::math::Mat3x4>> clip_end_frames(const assets::Model& model,
    const assets::Animation& clip);
[[nodiscard]] std::string lower(std::string_view value);
[[nodiscard]] std::string upper(std::string_view value);
[[nodiscard]] bool iequals(std::string_view left, std::string_view right) noexcept;
// WHD-05/WBR-05: an ENABLE_SPECIAL_ABILITY hardpoint of the type names this battlefield modifier.
[[nodiscard]] bool hardpoint_switches(const UnitType& unit, const BattlefieldBonus& bonus) noexcept;

// Tokens of a list-shaped value: split on commas and whitespace, empties dropped.
[[nodiscard]] std::vector<std::string> tokens(std::string_view text);
// An authored decimal. One trailing C float suffix (`1.0f`, `-3f`) is accepted.
[[nodiscard]] std::optional<Fixed> number(std::string_view text);
// A boolean tag's value as FoC reads it (AU-82): true for `1` or a first letter Y or T, false
// otherwise; nullopt for an empty or TBD placeholder.
[[nodiscard]] std::optional<bool> boolean(std::string_view text);

// `data/art/models/<name>` in lower case, with `.alo` added when absent.
[[nodiscard]] std::string model_path(std::string_view name);

// Collects unresolved rows, notes and input files while loading.
struct Report final {
    std::vector<Unresolved> unresolved;
    std::vector<Unresolved> notes;
    std::map<std::string, InputFile> inputs;

    // Load-local indices only. Keep the two streams independent and in first
    // occurrence order, even when the vectors grow or two owners hash alike.
    using ByOwner = std::unordered_multimap<std::size_t, std::size_t>;
    ByOwner unresolved_by_owner, notes_by_owner;

    void missing(std::string owner, std::string field, std::string value, std::string reason) {
        add(unresolved, unresolved_by_owner, {std::move(owner), std::move(field), std::move(value), std::move(reason)});
    }
    void note(std::string owner, std::string field, std::string value, std::string reason) {
        add(notes, notes_by_owner, {std::move(owner), std::move(field), std::move(value), std::move(reason)});
    }
    // A row found again (a list tag read twice) is kept once.
    static void add(std::vector<Unresolved>& rows, ByOwner& index, Unresolved row) {
        const auto key = std::hash<std::string>{}(row.owner);
        const auto [first, last] = index.equal_range(key);
        for (auto it = first; it != last; ++it) if (rows[it->second] == row) return;
        index.emplace(key, rows.size());
        rows.push_back(std::move(row));
    }
    void input(InputFile file) {
        auto key = file.logical_path;
        inputs.insert_or_assign(std::move(key), std::move(file));
    }
};

// LSL-P1, AU-80..82: one authored float as the retail parser reads it (`Object::fixed`, the nested ability and
// hardpoint tables): the leading number, text reads 0, a huge value saturates, one C float suffix is plain; every
// other coercion leaves a note, never an unresolved row. nullopt only for an empty or `TBD` placeholder.
[[nodiscard]] std::optional<Fixed> real(Report& report, std::string_view owner, std::string_view tag, std::string_view text);
// One float token inside a list or row. `TBD` there is text, not a whole-tag placeholder: it reads 0 (LSL-P1), with a note.
[[nodiscard]] Fixed row_real(Report& report, std::string_view owner, std::string_view tag, std::string_view token);

// LSL-12, LSL-P1: a 3D vector tag read the retail way: each of the first three entries (commas and whitespace split
// them) is a float parse, a missing entry keeps zero and an extra entry is ignored, both with a note. A stray `-`
// entry therefore reads 0 and shifts the rest, as it does in the original's entry-wise parse (unverified in retail).
[[nodiscard]] Vec3 retail_vec3(Report& report, std::string_view owner, std::string_view tag, std::string_view text);

// The ability table bounds a reach or radius to 0 .. the combat distance bound (validate_ability_profile) and drops a type
// whose handler holds a value outside it; the original range-checks none. A value outside keeps the type loading at the
// nearest edge the table can hold, with a note naming the edge (`positive`: a radius must also stay above 0, so 0 or less
// takes the smallest positive radius, which protects nothing, as a zero radius does).
[[nodiscard]] Fixed ability_distance(Report& report, std::string_view owner, std::string_view tag, std::string_view text,
    Fixed value, bool positive = false);

using sim::tactical::truncated_frames;

// WPJ-08: Projectile_Acceleration_Per_Frame. The flight clamps speed to [0, max_mesh_extent], so a larger magnitude
// acts like this bound; it is held there to keep the table valid.
[[nodiscard]] inline Fixed held_acceleration(const Projectile& projectile) {
    const auto bound = sim::tactical::max_mesh_extent * Fixed::scale;
    return Fixed::from_raw(std::clamp(projectile.acceleration_per_frame.value_or(Fixed{}).raw(), -bound, bound));
}

// DEV-47: a reach (Fire_Range_Distance, Targeting_Max_Attack_Distance, Projectile_Max_Flight_Distance) or cone angle as a
// sim table takes it. A large value passes as authored; one saturated by the retail parse, or within a footprint of the Q24
// edge, reads `limit` whole units (negative: 0) with a load note, since the sim adds to it.
[[nodiscard]] Fixed held_extent(Fixed value, std::int64_t limit, core::LoadNoteBuffer* notes, const std::string& object,
    std::string_view tag);

// PR-C1/C2/C4: skipped placeholders, otherwise a signed, saturating decimal prefix.
// Reports coercions as notes rather than unresolved input; unsigned storage is a caller decision.
[[nodiscard]] std::optional<std::int32_t> read_integer(std::string_view text, Report& report,
    std::string_view owner, std::string_view field);

// A resolved object plus the raw variant layers (derived first). Single values follow ML-24;
// list selection follows the per-tag rules in docs/unit-data.md.
struct Object final {
    std::shared_ptr<const data::EffectiveObject> effective; // the catalog's own object, never null
    std::vector<const data::Definition*> layers;
    std::set<std::string> read_single; // lower-case tags read as one value

    [[nodiscard]] const data::XmlNode* single(std::string_view tag);
    void record_sources(std::vector<TagSource>& sources, std::initializer_list<std::string_view> tags,
                        std::size_t slot = 0) const;
    [[nodiscard]] std::string text(std::string_view tag);
    // A float tag as the retail parser reads it (LSL-P1, AU-82): the leading number, text reads 0, a huge value
    // saturates; each such coercion leaves a note, never an unresolved row. A placeholder (empty/TBD) leaves the
    // value unset (AU-80); when `required` the authored placeholder is a note and a tag never authored is the row.
    [[nodiscard]] std::optional<Fixed> fixed(std::string_view tag, Report& report, bool required);
    // An integer-typed tag (registry type signed or unsigned integer) read with the retail integer parse (LSA-P1):
    // the fraction is dropped toward zero, kept in a Fixed for the seconds consumers. Placeholders as `fixed`.
    [[nodiscard]] std::optional<Fixed> whole(std::string_view tag, Report& report, bool required);
    // The result of a tag with no value: the required-tag row, or a note for an authored placeholder.
    [[nodiscard]] std::optional<Fixed> absent_value(std::string_view tag, Report& report, bool required) const;
    // True when some layer authors `tag` as an empty or TBD placeholder.
    [[nodiscard]] bool authored_placeholder(std::string_view tag) const;
    // LSL-P1: a land float field read as the retail parser reads it; never unresolved, a value read other
    // than as written (trailing text, no number, saturated) leaves a note. Absent or a placeholder = nullopt.
    [[nodiscard]] std::optional<Fixed> retail_float(std::string_view tag, Report& report);
    [[nodiscard]] std::optional<std::int32_t> integer(std::string_view tag, Report& report, bool required);
    // Every occurrence from the most-derived layer that authors the tag.
    [[nodiscard]] std::vector<const data::XmlNode*> list(std::string_view tag, Report& report) const;
    // WABL-01/02: list dispatch and variant overlays for the two ability containers.
    [[nodiscard]] std::vector<const data::XmlNode*> ability_lists(std::string_view tag) const;
    // Notes for single-value tags authored more than once in one layer.
    void note_duplicates(Report& report) const;
};

// #9052: where an XML node was authored, for load notes (diagnostic provenance only).
[[nodiscard]] AuthoredSource authored_source(const data::SourceLocation& source);
// The object's own (most-derived) definition.
[[nodiscard]] AuthoredSource authored_source(const Object& object);

[[nodiscard]] std::optional<Object> resolve(const data::Catalog& catalog, std::string_view id,
                                            data::Category category, std::string_view owner,
                                            std::string_view field, Report& report);

// GDR-30 (docs/game-data-rules.md): whether this is one of the game's own models whose files differ between the releases of
// the game by rounding alone.
[[nodiscard]] bool rounded_model(const assets::Source& source);
// One value of a bone's local frame (row * 4 + column; column 3 is the position) in Q24. For a rounded model the directions
// go to the nearest 1/8192 and the positions to the nearest 1/512.
[[nodiscard]] core::Result<Fixed> bone_value(const assets::Bone& bone, std::size_t row, std::size_t column, bool rounded);
// One clip sample's local transform in Q24, its rotation normalized; empty when a value does not convert.
[[nodiscard]] std::optional<sim::tactical::LandWeaponAnimation::Key> animation_key(const assets::AnimationSample& sample);

// Bone-name lookup, ASCII case-insensitive, first match in bone order.
[[nodiscard]] std::optional<std::size_t> bone_index(const assets::Model& model, std::string_view bone);
[[nodiscard]] Vec3 translation(const sim::math::Mat3x4& frame) noexcept;
// A model point in the unit's frame: turned to the unit's x axis and scaled.
[[nodiscard]] std::optional<Vec3> unit_frame_point(const Vec3& point, const std::optional<Fixed>& scale);
// WLAB-40/41: the arc of a bomb a land unit throws; empty for a projectile that is no usable GRENADE.
[[nodiscard]] std::optional<sim::tactical::FlightProfile> land_thrown_flight(const Projectile& projectile, core::LoadNoteBuffer* notes);
// A frame's x, y and z axes: its rotation columns.
[[nodiscard]] std::array<Vec3, 3> axes(const sim::math::Mat3x4& frame) noexcept;
// The union of the model's collidable meshes, each placed by its bone's bind frame; nothing when
// the model has no collidable mesh (#74).
[[nodiscard]] std::optional<CollisionBounds> collision_bounds(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames, bool model_box = false);
[[nodiscard]] std::vector<CollisionBounds> crusher_bounds(
    const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames);
// #10434 (SSU-13): grows `box` by a hardpoint's attached model. The attached model is one collision-enabled sub-object
// of the owner's model, whatever its meshes are: the box of all its meshes, placed at `base`, joins the box.
void add_attached_bounds(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, std::optional<CollisionBounds>& box);
// Grows `box` to hold `added`.
void include_bounds(std::optional<CollisionBounds>& box, const CollisionBounds& added);
// #536: the model's collidable meshes with their triangles, each vertex placed by its bone's bind
// frame and then by `base` (the owner's attachment frame for a hardpoint's model), appended in
// mesh order; `hardpoint` tags the meshes of a hardpoint's attached model.
void append_collision_meshes(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames,
    const sim::math::Mat3x4& base, std::uint32_t hardpoint, std::vector<CollisionMesh>& out);
// LBS-05: the noncollidable mesh named "shield" of a base shield's model (its dome), placed like the collidable meshes.
// Empty triangles when the model has none.
[[nodiscard]] CollisionMesh dome_mesh(const assets::Model& model, const std::vector<sim::math::Mat3x4>& frames);

// The GameObjectCategoryType and GameObjectPropertiesType dynamic enums (#270).
void load_enums(const vfs::Vfs& filesystem, UnitTables& tables, Report& report);
[[nodiscard]] std::optional<std::uint64_t> enum_number(std::string_view text);
// A case-insensitive enum lookup; nullopt when the name is not in the enum.
[[nodiscard]] std::optional<std::uint64_t> enum_value(const std::vector<EnumValue>& values, std::string_view name);
// The OR of named enum bits; each unknown name is reported and adds nothing.
[[nodiscard]] std::uint64_t enum_bits(const std::vector<EnumValue>& values, const std::vector<std::string>& names,
                                      const std::string& owner, std::string_view field, Report& report);
// The engine's object classes (schema names, not data names) that make a land object a structure.
[[nodiscard]] bool land_structure_class(std::string_view xml_type);
// WRB-01/05: the land bodies whose initially disabled block handler a held upgrade can switch on.
[[nodiscard]] bool land_block_class(std::string_view xml_type);
// LC-16..20: land-only trigger enum and logical material settings.
void load_land_surfaces(const vfs::Vfs& filesystem, UnitTables& tables, Report& report);
// Needs load_enums first: Attack_Priorities names are classified against both enums.
void load_priority_sets(const vfs::Vfs& filesystem, const std::vector<std::string>& wanted,
                        UnitTables& tables, Report& report);
void load_constants(const vfs::Vfs& filesystem, const std::set<std::string>& damage_types,
                    const std::set<std::string>& armor_types, UnitTables& tables, Report& report);

} // namespace eawr::units::detail
