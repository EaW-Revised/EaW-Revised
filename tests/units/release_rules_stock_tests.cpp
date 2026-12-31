// What the data rules (docs/game-data-rules.md) and the model rounding (GDR-30) change in the installed game.
//
// The game is mounted as the programs mount it, then once more with the same files under other layer names, where no rule
// and no rounding applies, and the two loads are compared in full. A game with the Steam data patch must keep every
// object, registry file and map, and the rounding may move only the bone-derived values of the units that use the two
// named models. It prints names and our own differences; no value of the game is kept here.

#include "../support/env.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"
#include "unit_internal.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace assets = eawr::assets;
namespace data = eawr::data;
namespace units = eawr::units;
namespace vfs = eawr::vfs;
using eawr::sim::math::Fixed;
using eawr::sim::math::Vec3;

int failures = 0;
void expect(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

constexpr std::string_view off = "-off";
constexpr std::string_view cruiser_model = "nv_jedicruiser.alo";
constexpr std::string_view platform_model = "rv_gargantuan.alo";

std::string without_off(std::string text) {
    for (auto at = text.find(off); at != std::string::npos; at = text.find(off, at)) text.erase(at, off.size());
    return text;
}

struct Game {
    std::optional<vfs::Vfs> files;
    std::optional<data::Catalog> catalog;
};

Game open(const std::filesystem::path& root, const bool rules) {
    Game game;
    auto roots = vfs::mod_chain_roots({});
    roots.emplace_back("expansion", root / "corruption" / "Data");
    roots.emplace_back("base", root / "GameData" / "Data");
    auto chain = vfs::resolve_manifest_chain(roots);
    expect(chain.has_value(), "the game's folders resolve");
    if (!chain) return game;
    std::vector<vfs::MountSpec> specs;
    for (auto& manifest : chain.value()) {
        // Only the layer name changes, after the archive order is settled: the same files win in the same places.
        if (!rules) manifest.mount.layer_id += off;
        specs.push_back(std::move(manifest.mount));
    }
    auto files = vfs::Vfs::mount(specs);
    expect(files.has_value(), "the game mounts");
    if (!files) return game;
    game.files.emplace(std::move(files).value());
    auto loaded = data::load_catalog(*game.files, data::Profile::foc);
    expect(loaded.has_value(), "the game's catalog loads");
    if (loaded) game.catalog.emplace(std::move(loaded.value().catalog));
    return game;
}

using Rows = std::map<std::string, std::string>; // what, all of it

std::size_t compare(const Rows& on, const Rows& without, const std::string_view what) {
    std::set<std::string> names;
    for (const auto& [name, text] : on)
        if (const auto other = without.find(name); other == without.end() || other->second != text) names.insert(name);
    for (const auto& [name, text] : without) if (!on.contains(name)) names.insert(name);
    std::cout << what << ": " << on.size() << " compared, " << names.size() << " differ\n";
    for (const auto& name : names) std::cout << "    " << name << '\n';
    expect(!on.empty(), std::string(what) + " were found");
    expect(names.empty(), std::string(what) + " are the same with the rules on and off");
    return names.size();
}

Rows file_rows(const vfs::Vfs& files) {
    Rows out;
    const auto records = files.enumerate();
    expect(records.has_value(), "the files are listed");
    if (!records) return out;
    for (const auto& record : records.value())
        out[record.canonical_path] = std::to_string(record.size) + " " + std::string(vfs::to_string(record.origin)) + " "
            + without_off(record.source_id);
    return out;
}

void field(std::string& out, const std::string_view text) {
    out += std::to_string(text.size()) + ":";
    out += text;
}
template <typename T> void number(std::string& out, const T value) { out += std::to_string(value) + ","; }
void source(std::string& out, const data::SourceLocation& at) {
    field(out, at.logical_path);
    field(out, without_off(at.source_id));
    number(out, at.line);
    number(out, at.column);
}

void element(std::string& out, const data::XmlNode& node) {
    field(out, node.name);
    field(out, node.raw_text);
    for (const auto& attribute : node.attributes) { field(out, attribute.name); field(out, attribute.value); }
    source(out, node.source);
    number(out, static_cast<int>(node.schema_status));
    field(out, node.schema_ref);
    number(out, static_cast<int>(node.merge_mode));
    number(out, static_cast<int>(node.multiple_allowed));
    out += "{";
    for (const auto& child : node.children) element(out, child);
    out += "}";
}

Rows definition_rows(const data::Catalog& catalog) {
    Rows out;
    std::size_t place = 0;
    for (const auto& definition : catalog.definitions()) {
        std::string text;
        field(text, definition.id);
        field(text, definition.type_name);
        field(text, definition.schema_type_name);
        number(text, definition.registry_order);
        number(text, definition.definition_order);
        number(text, static_cast<int>(definition.active));
        number(text, static_cast<int>(definition.winner));
        number(text, static_cast<int>(definition.namespace_winner));
        element(text, definition.root);
        // The place keeps the order of the definitions in the comparison.
        out[std::to_string(place++) + " " + std::string(data::to_string(definition.category)) + " " + definition.id] = std::move(text);
    }
    return out;
}

Rows object_rows(const data::Catalog& catalog) {
    Rows out;
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.id.empty()) continue;
        const auto object = catalog.resolve(definition.id, definition.category);
        std::string text;
        if (!object) field(text, object.error().code);
        else {
            field(text, object.value().type_name);
            for (const auto& value : object.value().values) element(text, value.value);
        }
        out[std::string(data::to_string(definition.category)) + " " + definition.id] = std::move(text);
    }
    return out;
}

Rows registry_rows(const data::Catalog& catalog) {
    Rows out;
    std::size_t place = 0;
    for (const auto& file : catalog.registry_files()) {
        std::string text;
        field(text, file.registry_path);
        field(text, file.included_path);
        number(text, file.include_order);
        number(text, static_cast<int>(file.loaded));
        field(text, file.outcome);
        field(text, file.input_sha256.value_or(""));
        out[std::to_string(place++) + " " + std::string(data::to_string(file.category)) + " " + file.included_path] = std::move(text);
    }
    return out;
}

void bytes(std::string& out, const std::vector<std::byte>& values) {
    number(out, values.size());
    for (const auto value : values) out.push_back(static_cast<char>(value));
}
void raw(std::string& out, const std::vector<assets::RawField>& fields) {
    number(out, fields.size());
    for (const auto& value : fields) { number(out, value.id); number(out, value.byte_offset); bytes(out, value.bytes); }
}
void chunks(std::string& out, const std::vector<assets::RawChunk>& values) {
    number(out, values.size());
    for (const auto& value : values) {
        number(out, value.id);
        number(out, static_cast<int>(value.group));
        number(out, value.header_offset);
        bytes(out, value.payload);
        chunks(out, value.children);
    }
}
void real(std::string& out, const float value) { number(out, std::bit_cast<std::uint32_t>(value)); }
void point(std::string& out, const std::optional<assets::Vec3f>& value) {
    number(out, static_cast<int>(value.has_value()));
    if (value) { real(out, value->x); real(out, value->y); real(out, value->z); }
}
template <typename T> void maybe(std::string& out, const std::optional<T>& value) {
    number(out, static_cast<int>(value.has_value()));
    if (value) number(out, *value);
}
void maybe_text(std::string& out, const std::optional<std::string>& value) {
    number(out, static_cast<int>(value.has_value()));
    if (value) field(out, *value);
}

std::string whole(const assets::Map& map) {
    std::string out;
    field(out, map.source.logical_path);
    field(out, without_off(map.source.source_id));
    number(out, map.source.stored_size);
    number(out, map.format_version);
    number(out, map.kind ? static_cast<int>(*map.kind) : 0);
    maybe(out, map.lobby.capacity);
    maybe(out, map.lobby.levels);
    maybe(out, map.lobby.owner);
    maybe(out, map.lobby.terrain);
    maybe_text(out, map.lobby.game_types);
    maybe(out, map.lobby.custom);
    maybe(out, map.lobby.new_markers);
    number(out, static_cast<int>(map.lobby.start_positions.has_value()));
    if (map.lobby.start_positions)
        for (const auto& start : *map.lobby.start_positions) { real(out, start.x); real(out, start.y); }
    raw(out, map.root_fields);
    maybe_text(out, map.context_name);
    maybe_text(out, map.display_name_key);
    number(out, static_cast<int>(map.declared_extents.has_value()));
    if (map.declared_extents) { real(out, map.declared_extents->first); real(out, map.declared_extents->second); }
    chunks(out, map.chunks);
    for (const auto& notice : map.notices) {
        number(out, notice.chunk_type);
        number(out, notice.byte_offset);
        number(out, notice.byte_size);
        field(out, notice.message);
    }
    for (const auto& issue : map.issues) {
        number(out, static_cast<int>(issue.issue));
        field(out, issue.chunk_path);
        number(out, issue.byte_offset);
        number(out, issue.byte_size);
        maybe(out, issue.record_ordinal);
        maybe(out, issue.field_id);
        field(out, issue.message);
    }
    for (const auto& volume : map.volumes) {
        number(out, volume.min_field_id);
        number(out, volume.max_field_id);
        point(out, volume.minimum);
        point(out, volume.maximum);
    }
    raw(out, map.volume_fields);
    for (const auto& environment : map.environments) {
        number(out, environment.record_ordinal);
        raw(out, environment.fields);
        maybe_text(out, environment.name);
        maybe_text(out, environment.primary_sky);
        maybe_text(out, environment.secondary_sky);
        maybe_text(out, environment.cloud_texture);
    }
    for (const auto& water : map.water_records) { field(out, water.chunk_path); number(out, water.byte_offset); raw(out, water.fields); }
    for (const auto& texture : map.water_textures) { number(out, texture.field_id); field(out, texture.logical_name); }
    bytes(out, map.raw_passability);
    for (const auto& placement : map.placements) {
        number(out, placement.key.record_ordinal);
        number(out, placement.byte_offset);
        maybe(out, placement.serialized_object_id);
        maybe(out, placement.type_crc);
        number(out, static_cast<int>(placement.type_resolution));
        for (const auto& type : placement.type_candidates) {
            field(out, type.logical_name);
            source(out, type.source);
            maybe_text(out, type.model_name);
            maybe_text(out, type.land_model_name);
            maybe_text(out, type.space_model_name);
        }
        point(out, placement.position);
        point(out, placement.orientation_degrees);
        number(out, static_cast<int>(placement.orientation_status));
        maybe_text(out, placement.hint);
        raw(out, placement.fields);
    }
    number(out, static_cast<int>(map.terrain.has_value()));
    if (map.terrain) {
        const auto& terrain = *map.terrain;
        number(out, terrain.width);
        number(out, terrain.height);
        number(out, terrain.cell_count);
        number(out, terrain.slot_count);
        real(out, terrain.cell_spacing);
        real(out, terrain.height_scale);
        raw(out, terrain.header_fields);
        for (const auto& sample : terrain.samples) {
            number(out, sample.height_sample);
            number(out, sample.material_slot);
            number(out, sample.vertex_intensity);
        }
        for (const auto& material : terrain.materials) {
            raw(out, material.fields);
            maybe_text(out, material.primary_texture);
            maybe_text(out, material.secondary_texture);
        }
        bytes(out, terrain.raw_plane);
    }
    number(out, static_cast<int>(map.semantic_complete));
    return out;
}

// Every map of the game, and, for the report, which maps place an object that uses one of the two rounded models.
Rows map_rows(const Game& game, const std::set<std::string>& rounded_types, std::set<std::string>* placing) {
    Rows out;
    const auto types = assets::object_type_catalog(*game.catalog);
    const auto records = game.files->enumerate("data/art/maps/", ".ted");
    expect(records.has_value(), "the maps are listed");
    if (!records) return out;
    for (const auto& record : records.value()) {
        const auto map = assets::load_map(*game.files, record.canonical_path, types);
        if (!map) { out[record.canonical_path] = "refused " + std::string(map.error().code); continue; }
        out[record.canonical_path] = whole(map.value());
        if (!placing) continue;
        for (const auto& placement : map.value().placements)
            for (const auto& type : placement.type_candidates)
                if (rounded_types.contains(type.logical_name)) placing->insert(record.canonical_path + " places " + type.logical_name);
    }
    return out;
}

bool is_rounded_name(const std::optional<std::string>& name) {
    return name && (eawr::core::iequals(*name, cruiser_model) || eawr::core::iequals(*name, platform_model));
}

double whole_units(const std::int64_t raw_value) { return static_cast<double>(raw_value) / static_cast<double>(Fixed::scale); }
std::int64_t distance(const Fixed a, const Fixed b) { return std::llabs(a.raw() - b.raw()); }
std::int64_t distance(const Vec3& a, const Vec3& b) {
    return std::max({distance(a.x, b.x), distance(a.y, b.y), distance(a.z, b.z)});
}

struct Change {
    std::size_t values{};   // values that differ
    std::int64_t largest{}; // in Q24, per axis
    void take(const std::int64_t by) {
        if (by == 0) return;
        ++values;
        largest = std::max(largest, by);
    }
    void take(const Vec3& a, const Vec3& b) { take(distance(a, b)); }
    void print(const std::string_view what) const {
        if (values) std::cout << "        " << what << ": " << values << " differ, at most " << whole_units(largest) << '\n';
    }
};

// Compares the two points and then makes `a` equal to `b`, so what is left of the unit shows any other difference.
void take(Change& positions, Change& axes, units::BonePoint& a, const units::BonePoint& b) {
    if (a.position && b.position) positions.take(*a.position, *b.position);
    if (a.axes && b.axes)
        for (std::size_t i = 0; i < 3; ++i) axes.take((*a.axes)[i], (*b.axes)[i]);
    if (a.position.has_value() == b.position.has_value()) a.position = b.position;
    if (a.axes.has_value() == b.axes.has_value()) a.axes = b.axes;
}

// The same for a bone's frame: column 3 is the position, the others are the axes.
void take(Change& positions, Change& axes, eawr::sim::math::Mat3x4& a, const eawr::sim::math::Mat3x4& b) {
    positions.take(units::detail::translation(a), units::detail::translation(b));
    const auto left = units::detail::axes(a);
    const auto right = units::detail::axes(b);
    for (std::size_t i = 0; i < 3; ++i) axes.take(left[i], right[i]);
    a = b;
}

// The land rig takes three kinds of frames from the model's bones: its root, the frame of a mount's socket and the local
// frames of a skeleton without an idle clip. Its keys come from the animation files, which are not rounded, so they stay
// compared like everything else in it. Another number of mounts or frames is not rounding and stays a difference.
void take(Change& positions, Change& axes, eawr::sim::tactical::LandWeaponRig& a, const eawr::sim::tactical::LandWeaponRig& b) {
    if (!a.data || !b.data) return;
    auto rig = std::make_shared<eawr::sim::tactical::LandWeaponAnimation>(*a.data); // the loaded one is shared and constant
    take(positions, axes, rig->root, b.data->root);
    if (rig->mounts.size() == b.data->mounts.size())
        for (std::size_t i = 0; i < rig->mounts.size(); ++i) take(positions, axes, rig->mounts[i].bind, b.data->mounts[i].bind);
    if (rig->local_bind.size() == b.data->local_bind.size())
        for (std::size_t i = 0; i < rig->local_bind.size(); ++i) take(positions, axes, rig->local_bind[i], b.data->local_bind[i]);
    a.data = std::move(rig);
}

// GDR-30 sorts a rounded mesh's corners, so triangles are compared corner to nearest corner.
void take(Change& corners, std::vector<units::CollisionMesh>& a, const std::vector<units::CollisionMesh>& b) {
    if (a.size() != b.size()) return;
    for (std::size_t mesh = 0; mesh < a.size(); ++mesh) {
        if (a[mesh].triangles.size() != b[mesh].triangles.size()) return;
        for (std::size_t index = 0; index < a[mesh].triangles.size(); ++index) {
            const auto left = a[mesh].triangles[index];
            const auto right = b[mesh].triangles[index];
            for (const auto& corner : left)
                corners.take(std::min({distance(corner, right[0]), distance(corner, right[1]), distance(corner, right[2])}));
        }
        a[mesh].triangles = b[mesh].triangles;
    }
}

void describe(units::UnitType rounded, const units::UnitType& exact) {
    Change fire, fire_axes, attach, attach_axes, targets, target_axes, muzzles, muzzle_axes, corners, box, crushers, footprint, bays,
        rests, rig, rig_axes, other, other_axes;
    if (rounded.hardpoints.size() == exact.hardpoints.size()) {
        for (std::size_t i = 0; i < rounded.hardpoints.size(); ++i) {
            auto& a = rounded.hardpoints[i];
            const auto& b = exact.hardpoints[i];
            take(fire, fire_axes, a.fire_a, b.fire_a);
            take(fire, fire_axes, a.fire_b, b.fire_b);
            take(attach, attach_axes, a.attachment, b.attachment);
            take(other, other_axes, a.manual_turret, b.manual_turret);
            take(other, other_axes, a.manual_barrel, b.manual_barrel);
            other.take(a.manual_rest, b.manual_rest);
            other.take(a.manual_offset, b.manual_offset);
            a.manual_rest = b.manual_rest;
            a.manual_offset = b.manual_offset;
            if (a.bay_axis && b.bay_axis) { bays.take(*a.bay_axis, *b.bay_axis); a.bay_axis = b.bay_axis; }
        }
    }
    const auto points = [](Change& positions, Change& axes, std::vector<units::BonePoint>& a,
                           const std::vector<units::BonePoint>& b) {
        if (a.size() != b.size()) return;
        for (std::size_t i = 0; i < a.size(); ++i) take(positions, axes, a[i], b[i]);
    };
    points(targets, target_axes, rounded.target_bones, exact.target_bones);
    points(muzzles, muzzle_axes, rounded.muzzle_bones, exact.muzzle_bones);
    take(other, other_axes, rounded.survivor_bay, exact.survivor_bay);
    take(corners, rounded.collision_meshes, exact.collision_meshes);
    for (auto [a, b] : {std::pair{&rounded.collision, &exact.collision}, std::pair{&rounded.model_collision_box, &exact.model_collision_box}}) {
        if (!a->has_value() || !b->has_value()) continue;
        box.take((*a)->min, (*b)->min);
        box.take((*a)->max, (*b)->max);
        *a = *b;
    }
    // LC-23: one box per crusher mesh of the model. Another number of boxes is not rounding and stays a difference.
    if (rounded.crusher_boxes.size() == exact.crusher_boxes.size()) {
        for (std::size_t i = 0; i < rounded.crusher_boxes.size(); ++i) {
            crushers.take(rounded.crusher_boxes[i].min, exact.crusher_boxes[i].min);
            crushers.take(rounded.crusher_boxes[i].max, exact.crusher_boxes[i].max);
        }
        rounded.crusher_boxes = exact.crusher_boxes;
    }
    if (rounded.bone_rests.size() == exact.bone_rests.size()) {
        for (std::size_t i = 0; i < rounded.bone_rests.size(); ++i)
            rests.take(rounded.bone_rests[i].second, exact.bone_rests[i].second);
        rounded.bone_rests = exact.bone_rests;
    }
    take(rig, rig_axes, rounded.land_rig, exact.land_rig);
    take(other, other_axes, rounded.build_attachment, exact.build_attachment);
    // The footprint's half extents are read off the same collision meshes.
    for (auto [a, b] : {std::pair{&rounded.footprint.collision_x, &exact.footprint.collision_x},
                        std::pair{&rounded.footprint.collision_y, &exact.footprint.collision_y}}) {
        if (!a->has_value() || !b->has_value()) continue;
        footprint.take(distance(**a, **b));
        *a = *b;
    }
    if (rounded.object_turret && exact.object_turret) {
        auto& a = *rounded.object_turret;
        const auto& b = *exact.object_turret;
        take(other, other_axes, a.turret, b.turret);
        take(other, other_axes, a.barrel, b.barrel);
        other.take(a.rest, b.rest);
        a.rest = b.rest;
    }
    if (rounded.deploy_poses && exact.deploy_poses) {
        const auto clip = [&](units::DeployPoseData::Clip& a, const units::DeployPoseData::Clip& b) {
            if (a.segments.size() != b.segments.size()) return;
            for (std::size_t i = 0; i < a.segments.size(); ++i) {
                if (a.segments[i].points.size() != b.segments[i].points.size()) continue;
                for (std::size_t j = 0; j < a.segments[i].points.size(); ++j) other.take(a.segments[i].points[j], b.segments[i].points[j]);
                a.segments[i].points = b.segments[i].points;
            }
        };
        clip(rounded.deploy_poses->deploy, exact.deploy_poses->deploy);
        clip(rounded.deploy_poses->undeploy, exact.deploy_poses->undeploy);
    }
    std::cout << "    " << exact.id << " (model units before Scale_Factor "
              << (exact.scale_factor ? whole_units(exact.scale_factor->raw()) : 1.0) << "):\n";
    fire.print("muzzle (fire bone) positions");
    fire_axes.print("muzzle (fire bone) axes");
    attach.print("hardpoint positions");
    attach_axes.print("hardpoint axes");
    targets.print("target bone positions");
    target_axes.print("target bone axes");
    muzzles.print("object muzzle positions");
    muzzle_axes.print("object muzzle axes");
    corners.print("collision mesh corners");
    box.print("collision boxes");
    crushers.print("crusher boxes");
    footprint.print("footprint half extents");
    bays.print("fighter bay axes");
    rests.print("bone rest positions read by scripts");
    rig.print("land rig positions");
    rig_axes.print("land rig axes");
    other.print("other bone points");
    other_axes.print("other bone axes");
    expect(rounded == exact, exact.id + ": nothing but the bone-derived values differs");
    if (rounded == exact) return;
    // Name what is left: every member that still differs.
    const auto differs = [&](const char* name, auto member) {
        if (!(rounded.*member == exact.*member)) std::cout << "        left over: " << name << " differs\n";
    };
#define EAWR_DIFFERS(name) differs(#name, &units::UnitType::name)
    EAWR_DIFFERS(tactical_bribe_cost);
    EAWR_DIFFERS(bribe_corrupted_modifier);
    EAWR_DIFFERS(bribe_uncorrupted_modifier);
    EAWR_DIFFERS(bounty_sp);
    EAWR_DIFFERS(bounty_mp);
    EAWR_DIFFERS(id);
    EAWR_DIFFERS(table_order);
    EAWR_DIFFERS(squadron_member);
    EAWR_DIFFERS(ground_company_member);
    EAWR_DIFFERS(source);
    EAWR_DIFFERS(kind);
    EAWR_DIFFERS(campaign_ship_class);
    EAWR_DIFFERS(campaign_hyperspace);
    EAWR_DIFFERS(xml_type);
    EAWR_DIFFERS(variant_chain);
    EAWR_DIFFERS(affiliation);
    EAWR_DIFFERS(model);
    EAWR_DIFFERS(model_path);
    EAWR_DIFFERS(scale_factor);
    EAWR_DIFFERS(hull);
    EAWR_DIFFERS(shield_points);
    EAWR_DIFFERS(shield_refresh_rate);
    EAWR_DIFFERS(energy_capacity);
    EAWR_DIFFERS(energy_refresh_rate);
    EAWR_DIFFERS(armor_type);
    EAWR_DIFFERS(shield_armor_type);
    EAWR_DIFFERS(damage_type);
    EAWR_DIFFERS(movement);
    EAWR_DIFFERS(targeting_priority_set);
    EAWR_DIFFERS(targeting_priority_set_index);
    EAWR_DIFFERS(targeting_max_attack_distance);
    EAWR_DIFFERS(targeting_min_attack_distance);
    EAWR_DIFFERS(targeting_stickiness_seconds);
    EAWR_DIFFERS(category_mask);
    EAWR_DIFFERS(category_bits);
    EAWR_DIFFERS(property_flags);
    EAWR_DIFFERS(property_bits);
    EAWR_DIFFERS(ai_combat_power);
    EAWR_DIFFERS(has_space_evaluator);
    EAWR_DIFFERS(has_land_evaluator);
    EAWR_DIFFERS(tech_level);
    EAWR_DIFFERS(base_level);
    EAWR_DIFFERS(previous_base_levels);
    EAWR_DIFFERS(fow_reveal_range);
    EAWR_DIFFERS(force_sensitive);
    EAWR_DIFFERS(land_repairing_frames);
    EAWR_DIFFERS(reveal);
    EAWR_DIFFERS(dense_fow_multiplier);
    EAWR_DIFFERS(multisample_fow);
    EAWR_DIFFERS(fog_box_offset);
    EAWR_DIFFERS(selectable);
    EAWR_DIFFERS(selection_denied);
    EAWR_DIFFERS(mouse_sensitive);
    EAWR_DIFFERS(bar_admitted);
    EAWR_DIFFERS(locomotion);
    EAWR_DIFFERS(cancels_hyperspace);
    EAWR_DIFFERS(movie_object);
    EAWR_DIFFERS(glory_cinematics);
    EAWR_DIFFERS(decoration);
    EAWR_DIFFERS(last_state_visible_under_fow);
    EAWR_DIFFERS(initial_state_visible_under_fow);
    EAWR_DIFFERS(never_fogged);
    EAWR_DIFFERS(neutral_fog_animation_index);
    EAWR_DIFFERS(shielded);
    EAWR_DIFFERS(vehicle_thief);
    EAWR_DIFFERS(conversion_blast);
    EAWR_DIFFERS(land_bribe);
    EAWR_DIFFERS(confusion);
    EAWR_DIFFERS(cable);
    EAWR_DIFFERS(conversion_replacement);
    EAWR_DIFFERS(vehicle_thief_inside_clone);
    EAWR_DIFFERS(force_disable_range);
    EAWR_DIFFERS(telekinesis_target);
    EAWR_DIFFERS(stunnable);
    EAWR_DIFFERS(earthquake_target);
    EAWR_DIFFERS(destroy_stunned_over_water);
    EAWR_DIFFERS(burning);
    EAWR_DIFFERS(land_attacks);
    EAWR_DIFFERS(uses_multiple_locomotors);
    EAWR_DIFFERS(primary_locomotor_name);
    EAWR_DIFFERS(secondary_locomotor_name);
    EAWR_DIFFERS(land_jump);
    EAWR_DIFFERS(projectile_type_count);
    EAWR_DIFFERS(alternate_projectile);
    EAWR_DIFFERS(alternate_projectile_index);
    EAWR_DIFFERS(permanent_weapon_swap);
    EAWR_DIFFERS(spawn_attack);
    EAWR_DIFFERS(passive_missile_shield_radius);
    EAWR_DIFFERS(ranged_target_z_adjust);
    EAWR_DIFFERS(fire_inaccuracy_fixed_radius);
    EAWR_DIFFERS(powered);
    EAWR_DIFFERS(land_obstacle);
    EAWR_DIFFERS(requires_base_power);
    EAWR_DIFFERS(provides_base_power);
    EAWR_DIFFERS(ion_stun_effect);
    EAWR_DIFFERS(damage_tracking);
    EAWR_DIFFERS(collision);
    EAWR_DIFFERS(model_collision_box);
    EAWR_DIFFERS(collision_meshes);
    EAWR_DIFFERS(collision_box_modifier);
    EAWR_DIFFERS(mouse_collide_sphere_radius);
    EAWR_DIFFERS(hides_when_built_on);
    EAWR_DIFFERS(visible_to_enemies_when_empty);
    EAWR_DIFFERS(damage_stages);
    EAWR_DIFFERS(damage_stage_sfx);
    EAWR_DIFFERS(gui_row);
    EAWR_DIFFERS(team_type);
    EAWR_DIFFERS(team_movement);
    EAWR_DIFFERS(team_reveal_range);
    EAWR_DIFFERS(team_dense_fow_multiplier);
    EAWR_DIFFERS(team_of_one_reveal_range);
    EAWR_DIFFERS(team_of_one_dense_fow_multiplier);
    EAWR_DIFFERS(team_hull);
    EAWR_DIFFERS(team_shield_points);
    EAWR_DIFFERS(team_abilities);
    EAWR_DIFFERS(team_special_abilities);
    EAWR_DIFFERS(victory_relevant);
    EAWR_DIFFERS(destroyed_with_hardpoints);
    EAWR_DIFFERS(hardpoints);
    EAWR_DIFFERS(weapon);
    EAWR_DIFFERS(target_bones);
    EAWR_DIFFERS(bone_rests);
    EAWR_DIFFERS(muzzle_bones);
    EAWR_DIFFERS(deployment_anim_rate);
    EAWR_DIFFERS(land_rig);
    EAWR_DIFFERS(deploy_poses);
    EAWR_DIFFERS(object_turret);
    EAWR_DIFFERS(deployed_weapon);
    EAWR_DIFFERS(abilities);
    EAWR_DIFFERS(special_abilities);
    EAWR_DIFFERS(healing_blobs);
    EAWR_DIFFERS(buzz_droids);
    EAWR_DIFFERS(cluster_bomb);
    EAWR_DIFFERS(team_buzz_droids);
    EAWR_DIFFERS(special_weapon_targets);
    EAWR_DIFFERS(inactive_abilities);
    EAWR_DIFFERS(ground_only_abilities);
    EAWR_DIFFERS(footprint);
    EAWR_DIFFERS(spawner);
    EAWR_DIFFERS(members);
    EAWR_DIFFERS(homogeneous);
    EAWR_DIFFERS(lua_script);
    EAWR_DIFFERS(script_on_type);
    EAWR_DIFFERS(build_cost_credits);
    EAWR_DIFFERS(strafe_distance);
    EAWR_DIFFERS(guard_chase_range);
    EAWR_DIFFERS(idle_chase_range);
    EAWR_DIFFERS(autonomous_move_extension_vs_attacker);
    EAWR_DIFFERS(attack_move_response_range);
    EAWR_DIFFERS(formation_error_tolerance);
    EAWR_DIFFERS(spin_away_on_death);
    EAWR_DIFFERS(spin_away_chance);
    EAWR_DIFFERS(spin_away_time);
    EAWR_DIFFERS(out_of_combat_defense);
    EAWR_DIFFERS(dead_projectile_collision);
    EAWR_DIFFERS(death_clones);
    EAWR_DIFFERS(death_fade_time);
    EAWR_DIFFERS(death_persistence_duration);
    EAWR_DIFFERS(production);
    EAWR_DIFFERS(capture_point);
    EAWR_DIFFERS(build_pad);
    EAWR_DIFFERS(respects_prebuilt_base);
    EAWR_DIFFERS(under_construction);
    EAWR_DIFFERS(living_projectile_collision);
    EAWR_DIFFERS(valid_target);
    EAWR_DIFFERS(target_stealth_units);
    EAWR_DIFFERS(squashable);
    EAWR_DIFFERS(squashable_by_supercrusher);
    EAWR_DIFFERS(supercrusher);
    EAWR_DIFFERS(squash_damage_type);
    EAWR_DIFFERS(crusher_boxes);
    EAWR_DIFFERS(turns_limited_turrets);
    EAWR_DIFFERS(special_weapon);
    EAWR_DIFFERS(planetary_weapon);
    EAWR_DIFFERS(tactical_super_weapon);
    EAWR_DIFFERS(special_unlocks);
    EAWR_DIFFERS(consume_after_special_fire);
    EAWR_DIFFERS(star_base);
    EAWR_DIFFERS(ai_dummy);
    EAWR_DIFFERS(unit_ai);
    EAWR_DIFFERS(targeting);
    EAWR_DIFFERS(attack_category_restrictions);
    EAWR_DIFFERS(influences_capture);
    EAWR_DIFFERS(ownership_sticks);
    EAWR_DIFFERS(community_property);
    EAWR_DIFFERS(ai_community_property);
    EAWR_DIFFERS(station_community_property);
    EAWR_DIFFERS(construction_blocker);
    EAWR_DIFFERS(child_persists);
    EAWR_DIFFERS(destroy_when_child_dies);
    EAWR_DIFFERS(pad_rebuild_seconds);
    EAWR_DIFFERS(tactical_respawn_seconds);
    EAWR_DIFFERS(capture_radius);
    EAWR_DIFFERS(capture_seconds);
    EAWR_DIFFERS(constructed_type);
    EAWR_DIFFERS(tactical_sale);
    EAWR_DIFFERS(tactical_sell_percentage);
    EAWR_DIFFERS(build_tab_space_units);
    EAWR_DIFFERS(build_attachment);
    EAWR_DIFFERS(follow_distance);
    EAWR_DIFFERS(score_cost_credits);
    EAWR_DIFFERS(score_combat_power);
    EAWR_DIFFERS(named_hero);
    EAWR_DIFFERS(generic_hero);
    EAWR_DIFFERS(special_weapon_in_space);
    EAWR_DIFFERS(team_named_hero);
    EAWR_DIFFERS(team_generic_hero);
    EAWR_DIFFERS(company_members);
    EAWR_DIFFERS(company_transport);
    EAWR_DIFFERS(deployed_space_type);
    EAWR_DIFFERS(creates_carried_heroes);
    EAWR_DIFFERS(display_contained_hero_bars);
    EAWR_DIFFERS(replenish_team);
    EAWR_DIFFERS(replenish_via_members);
    EAWR_DIFFERS(ability_team_dispatch);
    EAWR_DIFFERS(redirect_damage_to_teammates);
    EAWR_DIFFERS(destruction_survivors);
    EAWR_DIFFERS(survivor_minimum);
    EAWR_DIFFERS(survivor_maximum);
    EAWR_DIFFERS(survivor_flyout_distance);
    EAWR_DIFFERS(survivor_bay);
    EAWR_DIFFERS(survivor_ejection);
    EAWR_DIFFERS(death_projectiles);
    EAWR_DIFFERS(death_projectile_indices);
    EAWR_DIFFERS(retreat_self_destruct);
    EAWR_DIFFERS(retreat_self_destruct_index);
    EAWR_DIFFERS(max_squad_size);
    EAWR_DIFFERS(creates_team);
    EAWR_DIFFERS(land_cover_damage_factor);
#undef EAWR_DIFFERS
}

std::optional<units::UnitTables> tables(const Game& game, units::LoadInput input) {
    eawr::scene::VfsAssetCache cache(*game.files);
    input.catalog = &*game.catalog;
    input.filesystem = &*game.files;
    input.model = cache.access().model;
    auto loaded = units::load_unit_tables(input);
    expect(loaded.has_value(), "the unit tables load");
    if (!loaded) return std::nullopt;
    return std::move(loaded).value();
}

// One load with the rules on and off: the units that differ are named and described, and everything else is the same.
void units_of(const Game& on, const Game& without, const units::LoadInput& input, const std::string_view what,
              const std::set<std::string>& rounded_types) {
    auto a = tables(on, input);
    auto b = tables(without, input);
    if (!a || !b) return;
    std::cout << what << ": " << a->units.size() << " units, identity "
              << (units::content_identity(*a) == units::content_identity(*b) ? "equal" : "differs") << '\n';
    expect(a->units.size() == b->units.size(), std::string(what) + ": the same units load");
    if (a->units.size() != b->units.size()) return;
    // A type and its economy tags remember the file, line and layer they were read from; only the layer's name differs
    // between the two loads.
    for (auto& unit : b->units) {
        unit.source.layer = without_off(std::move(unit.source.layer));
        for (auto& row : unit.economy_sources) row.source.layer = without_off(std::move(row.source.layer));
    }
    for (std::size_t i = 0; i < a->units.size(); ++i) {
        if (a->units[i] == b->units[i]) continue;
        expect(rounded_types.contains(a->units[i].id), a->units[i].id + ": only a unit of a rounded model differs");
        describe(a->units[i], b->units[i]);
    }
    // Everything outside the units.
    const auto land_statics = a->land_static_objects == b->land_static_objects;
    std::cout << "    placed land objects: " << a->land_static_objects.size() << (land_statics ? ", equal" : ", differ") << '\n';
    a->units.clear();
    b->units.clear();
    a->land_static_objects.clear();
    b->land_static_objects.clear();
    expect(units::canonical_encoding(*a) == units::canonical_encoding(*b), std::string(what) + ": the other tables are the same");
}

// GDR-30: the largest change the rounding makes to a bone's own frame, and to where the bone stands in the model.
void bones_of(const Game& on, const Game& without, const std::string_view model) {
    const auto path = "data/art/models/" + std::string(model);
    eawr::scene::VfsAssetCache with_cache(*on.files);
    eawr::scene::VfsAssetCache without_cache(*without.files);
    const auto* rounded = with_cache.access().model(path);
    const auto* exact = without_cache.access().model(path);
    expect(rounded != nullptr && exact != nullptr, path + " loads");
    if (!rounded || !exact) return;
    expect(units::detail::rounded_model(rounded->source) && !units::detail::rounded_model(exact->source),
           path + " is rounded with the rules on only");
    Change directions, positions, placed;
    for (const auto& bone : rounded->bones)
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t column = 0; column < 4; ++column) {
                const auto a = units::detail::bone_value(bone, row, column, true);
                const auto b = units::detail::bone_value(bone, row, column, false);
                if (a && b) (column == 3 ? positions : directions).take(distance(a.value(), b.value()));
            }
    const auto a = units::bind_frames(*rounded);
    const auto b = units::bind_frames(*exact);
    expect(a.has_value() && b.has_value() && a.value().size() == b.value().size(), path + " composes");
    if (a && b && a.value().size() == b.value().size())
        for (std::size_t i = 0; i < a.value().size(); ++i)
            for (std::size_t row = 0; row < 3; ++row)
                placed.take(distance(a.value()[i].rows[row][3], b.value()[i].rows[row][3]));
    std::cout << "model " << model << ": " << rounded->bones.size() << " bones\n";
    directions.print("own directions");
    positions.print("own positions");
    placed.print("positions in the model");
}

int run() {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root) { std::cout << "SKIPPED: EAWR_EAW_GAME_ROOT is not set\n"; return 77; }
    const auto on = open(*root, true);
    const auto without = open(*root, false);
    if (!on.catalog || !without.catalog) return 1;

    std::set<std::string> rounded_types;
    for (const auto& type : assets::object_type_catalog(*on.catalog).entries)
        if (is_rounded_name(type.model_name) || is_rounded_name(type.land_model_name) || is_rounded_name(type.space_model_name))
            rounded_types.insert(type.logical_name);
    std::cout << "objects using a rounded model:";
    for (const auto& type : rounded_types) std::cout << ' ' << type;
    std::cout << '\n';
    expect(!rounded_types.empty(), "objects use the rounded models");

    compare(file_rows(*on.files), file_rows(*without.files), "files");
    compare(registry_rows(*on.catalog), registry_rows(*without.catalog), "registry files");
    compare(definition_rows(*on.catalog), definition_rows(*without.catalog), "object definitions");
    compare(object_rows(*on.catalog), object_rows(*without.catalog), "resolved objects");
    std::set<std::string> placing;
    compare(map_rows(on, rounded_types, &placing), map_rows(without, rounded_types, nullptr), "maps");
    for (const auto& row : placing) std::cout << "    " << row << '\n';

    units::LoadInput space;
    units_of(on, without, space, "default space tables", rounded_types);
    units::LoadInput space_rounded;
    space_rounded.types.assign(rounded_types.begin(), rounded_types.end());
    space_rounded.script_named_types = false;
    units_of(on, without, space_rounded, "space tables of the rounded objects", rounded_types);
    auto land_rounded = space_rounded;
    land_rounded.domain = eawr::sim::tactical::BattleDomain::land;
    units_of(on, without, land_rounded, "land tables of the rounded objects", rounded_types);

    bones_of(on, without, cruiser_model);
    bones_of(on, without, platform_model);
    return 0;
}

} // namespace

int main() {
    if (const int result = run(); result == 77) return 77;
    else if (result != 0) ++failures;
    if (failures == 0) std::cout << "release rules: the installed game keeps its objects and maps\n";
    return failures == 0 ? 0 : 1;
}
