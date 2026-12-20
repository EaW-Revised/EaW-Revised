#include "unit_internal.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace eawr::units {

const LandSurfaceSelector* UnitTables::land_surface_selector(const std::string_view type) const {
    const auto found = land_surface_selectors.find(detail::lower(type));
    return found == land_surface_selectors.end() ? nullptr : &found->second;
}

const sim::tactical::LandSurfaceProfile* UnitTables::land_surface_profile(const std::string_view name) const noexcept {
    for (const auto& profile : land_surface_profiles)
        if (detail::iequals(profile.name, name)) return &profile;
    return nullptr;
}

namespace detail {
namespace {
using Profile = sim::tactical::LandSurfaceProfile;
using State = sim::tactical::LandSurfaceState;
using Scalar = sim::tactical::LandSurfaceScalar;
using data::XmlNode;

// WLEN-32..34: only the six logical materials with verified numeric consumers.
// The mounted enum supplies trigger IDs. WLEN-35 excludes mud speed.
struct Surface {
    std::string_view name;
    std::int32_t id;
    enum Kind { good, high, slow, hazard } kind;
};
constexpr Surface surfaces[] = {
    {"GOOD_GROUND", 12, Surface::good}, {"HIGH_GROUND", 13, Surface::high},
    {"SLOW_GROUND", 14, Surface::slow}, {"WATER", 4, Surface::slow},
    {"DAMAGE_GROUND", 15, Surface::hazard}, {"LAVA", 8, Surface::hazard},
};

std::string read_name(const XmlNode& node, Report& report) {
    std::optional<std::string> name;
    for (const auto& attribute : node.attributes) {
        if (!iequals(attribute.name, "Name")) continue;
        data::tag_trace::used_attribute(node, attribute.name);
        if (name) {
            report.note(node.source.logical_path, node.name, *name, "ambiguous name attribute");
            return {};
        }
        name = trim(attribute.value);
    }
    if (!name || name->empty()) {
        report.note(node.source.logical_path, node.name, {}, "missing surface name");
        return {};
    }
    return *name;
}

Scalar read_scalar(const XmlNode& row, const std::string& owner, const std::string_view tag, Report& report) {
    Scalar result;
    for (const auto& node : row.children) {
        if (!iequals(node.name, tag)) continue;
        data::tag_trace::used(node);
        if (node.children.empty() && data::retail::is_placeholder(node.raw_text)) continue;
        if (result.state != State::missing) {
            report.note(owner, node.name, trim(node.raw_text), "ambiguous surface setting");
            return {State::ambiguous, std::nullopt};
        }
        if (node.children.empty()) result.value = number(node.raw_text);
        result.state = result.value ? State::authored : State::malformed;
        if (!result.value) report.note(owner, node.name, trim(node.raw_text), "malformed surface setting");
    }
    return result;
}

void read_material(Profile& profile, const XmlNode& row, Report& report) {
    const auto name = read_name(row, report);
    for (const auto& surface : surfaces) {
        if (!iequals(name, surface.name)) continue;
        const auto duplicate = std::find_if(profile.materials.begin(), profile.materials.end(),
            [&](const auto& m) { return m.surface == surface.id; });
        if (duplicate != profile.materials.end()) {
            *duplicate = {surface.id, State::ambiguous, {}};
            report.note(profile.name, row.name, name, "ambiguous surface material");
            return;
        }
        const auto owner = profile.name + "/" + name;
        const auto read = [&](std::string_view tag) { return read_scalar(row, owner, tag, report); };
        Profile::Material material{surface.id, State::authored, {}};
        auto& settings = material.settings;
        switch (surface.kind) {
        case Surface::good:
            settings.defense_mod = read("Defense_Mod");
            settings.damage_mod = read("Damage_Mod");
            break;
        case Surface::high:
            settings.fow_reveal_range_mod = read("FOW_Reveal_Range_Mod");
            settings.fire_range_mod = read("Fire_Range_Mod");
            break;
        case Surface::slow:
            settings.speed_mod = read("Speed_Mod");
            break;
        case Surface::hazard:
            settings.terrain_damage = read("Terrain_Damage");
            settings.terrain_damage_delay_seconds = read("Terrain_Damage_Delay");
            break;
        }
        profile.materials.push_back(std::move(material));
        return;
    }
}

} // namespace

void load_land_surfaces(const vfs::Vfs& filesystem, UnitTables& tables, Report& report) {
    // These are standalone tables, not game object registry entries. Resolve each through
    // the same VFS as the effective bodies, including loose files and mod mount precedence.
    auto& profiles = tables.land_surface_profiles;
    std::map<std::string, std::size_t> indices;
    const auto index_of = [&](const std::string& name) {
        const auto [it, inserted] = indices.try_emplace(lower(name), profiles.size());
        if (inserted) profiles.emplace_back().name = name;
        return it->second;
    };
    const auto load = [&](const std::string_view path, const std::string_view root, State& unavailable)
        -> std::optional<data::XmlDocument> {
        auto document = data::load_document(filesystem, path);
        if (!document) {
            if (document.error().code != vfs::diagnostic_codes::not_found) unavailable = State::malformed;
            report.note("SurfaceFX", "file", std::string(path), document.error().message);
            return std::nullopt;
        }
        const auto& file = document.value();
        report.input({file.source.logical_path, file.source.source_id, file.source.layer_id, file.input_sha256});
        data::tag_trace::document(file.root);
        if (!iequals(file.root.name, root)) {
            unavailable = State::malformed;
            report.note(std::string(path), "root", file.root.name, "expected " + std::string(root));
            return std::nullopt;
        }
        return std::move(document).value();
    };

    State absent_trigger = State::missing, absent_definition = State::missing;
    if (const auto triggers = load("data/xml/enum/surfacefxtriggertype.xml", "EnumDefinition", absent_trigger)) {
        std::map<std::uint64_t, std::size_t> ids;
        for (const auto& node : triggers->root.children) {
            data::tag_trace::used(node);
            const auto index = index_of(node.name);
            auto& profile = profiles[index];
            const auto id = enum_number(node.raw_text);
            if (profile.trigger_state != State::missing) {
                profile.trigger_state = State::ambiguous;
                report.note("SurfaceFXTriggerType", node.name, trim(node.raw_text), "duplicate trigger name");
            } else if (!id || !node.children.empty()) {
                profile.trigger_state = State::malformed;
                report.note("SurfaceFXTriggerType", node.name, trim(node.raw_text), "malformed trigger id");
            } else {
                profile.trigger_state = State::authored;
                profile.trigger = id;
            }
            if (!id || !node.children.empty()) continue;
            const auto [other, unique] = ids.try_emplace(*id, index);
            if (!unique && other->second != index) {
                profiles[other->second].trigger_state = profile.trigger_state = State::ambiguous;
                report.note("SurfaceFXTriggerType", node.name, trim(node.raw_text), "duplicate trigger id");
            }
        }
    }
    if (const auto effects = load("data/xml/surfacefx.xml", "SurfaceEffects", absent_definition)) {
        for (const auto& node : effects->root.children) {
            if (!iequals(node.name, "SurfaceFX")) continue;
            const auto name = read_name(node, report);
            if (name.empty()) continue;
            const auto index = index_of(name);
            auto& profile = profiles[index];
            if (profile.definition != State::missing) {
                profile.definition = State::ambiguous;
                profile.materials.clear();
                report.note("SurfaceFX", node.name, name, "ambiguous surface profile");
                continue;
            }
            profile.definition = State::authored;
            for (const auto& row : node.children)
                if (iequals(row.name, "Surface_Settings")) read_material(profile, row, report);
        }
    }
    for (auto& profile : profiles) {
        if (profile.trigger_state == State::missing) profile.trigger_state = absent_trigger;
        if (profile.trigger_state != State::authored) profile.trigger.reset();
        if (profile.definition == State::missing) profile.definition = absent_definition;
    }
}

} // namespace detail
} // namespace eawr::units
