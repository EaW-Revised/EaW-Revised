// Shader route classification and the model-header shader audit (docs/load-notes.md, EAWR-LOAD-2000). Every model is a
// synthetic chunk stream invented here: a mesh with a stored-visibility word and one material chunk per submesh. No
// installation is read.

#include "../support/check.hpp"
#include "../support/compiled_effect.hpp"
#include "eawr/assets/model_shaders.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/changed_effects.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/scene/checked_effects.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eawr::scene::ShaderRoute;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

using Bytes = std::vector<std::byte>;

void put_u32(Bytes& out, const std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
}

Bytes chunk(const std::uint32_t type, const bool group, const Bytes& payload) {
    Bytes out;
    put_u32(out, type);
    put_u32(out, static_cast<std::uint32_t>(payload.size()) | (group ? 0x80000000U : 0U));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Bytes text(const std::string_view value) {
    Bytes out;
    for (const char c : value) out.push_back(static_cast<std::byte>(c));
    out.push_back(std::byte{});
    return out;
}

Bytes concat(const std::vector<Bytes>& parts) {
    Bytes out;
    for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}

// One mesh chunk: name, info (hidden word set from `visible`), then one material chunk per shader, with geometry stand-in
// bytes between them so the scan has something to seek over.
Bytes mesh(const std::string_view name, const bool visible, const std::vector<std::string>& shaders) {
    Bytes info;
    put_u32(info, static_cast<std::uint32_t>(shaders.size()));
    for (int i = 0; i < 6; ++i) put_u32(info, 0);
    put_u32(info, 0);               // reserved word
    put_u32(info, visible ? 0 : 1); // hidden word
    put_u32(info, 0);               // collidable
    std::vector<Bytes> children{chunk(0x401, false, text(name)), chunk(0x402, false, info)};
    for (const std::string& shader : shaders) {
        children.push_back(chunk(0x10100, true, chunk(0x10101, false, text(shader))));
        children.push_back(chunk(0x10000, true, Bytes(64, std::byte{0x5a})));
    }
    return chunk(0x400, true, concat(children));
}

Bytes model(const std::vector<Bytes>& meshes) {
    std::vector<Bytes> parts{chunk(0x200, true, Bytes(16, std::byte{1}))}; // a skeleton stand-in
    parts.insert(parts.end(), meshes.begin(), meshes.end());
    return concat(parts);
}

void scan_contracts() {
    const Bytes bytes = model({mesh("Hull", true, {"MeshGloss.fx", "MeshBumpReflectColorize.fx"}),
                               mesh("Collision", false, {"Default.fx"}), mesh("Glow", true, {"MeshGlow.fx"})});
    const auto scan = eawr::assets::scan_model_shaders(bytes);
    expect(scan.complete, "a well-formed model scans completely");
    expect(scan.meshes.size() == 4, "one entry per submesh, in file order");
    if (scan.meshes.size() != 4) return;
    expect(scan.meshes[0].shader == "MeshGloss.fx" && scan.meshes[0].visible, "the first submesh and its visibility");
    expect(scan.meshes[1].shader == "MeshBumpReflectColorize.fx" && scan.meshes[1].visible, "a mesh's submeshes share its flag");
    expect(scan.meshes[2].shader == "Default.fx" && !scan.meshes[2].visible, "a stored-hidden mesh is marked hidden");
    expect(scan.meshes[3].shader == "MeshGlow.fx" && scan.meshes[3].visible, "the next mesh resets the flag");

    Bytes cut = bytes;
    cut.resize(cut.size() - 20);
    const auto truncated = eawr::assets::scan_model_shaders(cut);
    expect(!truncated.complete, "a truncated model reports an incomplete scan");
    expect(!truncated.meshes.empty(), "the meshes before the fault are kept");

    expect(eawr::assets::scan_model_shaders(model({})).meshes.empty(), "a model with no mesh chunk has no shaders");
    expect(eawr::assets::scan_model_shaders(Bytes{}).complete, "an empty file scans as empty, not as a fault");
}

void route_contracts() {
    const auto route = [](const std::string_view shader, const bool missing = false, const bool translated = false) {
        return eawr::scene::shader_route(shader, missing, translated);
    };
    expect(route("MeshGloss.fx") == ShaderRoute::hand_adapter, "a selector program is a hand adapter");
    expect(route("MeshGloss.fxo") == ShaderRoute::hand_adapter, "a compiled spelling reaches the same adapter");
    expect(route("MESHSHIELD.FX") == ShaderRoute::hand_adapter, "the source shield name routes, ASCII case-insensitively");
    expect(route("MeshAlpha.fxo") == ShaderRoute::hand_adapter, "the compiled alpha name routes");
    // The compiled spellings mod models author that no list named (a hull and a tree).
    expect(route("Meshbumpcolorize.fxo") == ShaderRoute::hand_adapter && route("MESHBUMPCOLORIZE.FXO") == ShaderRoute::hand_adapter
               && route("Tree.fxo") == ShaderRoute::hand_adapter,
           "every adapter accepts its compiled spelling");
    expect(route("Planet.fx") == ShaderRoute::planet && route("Planet.fxo") == ShaderRoute::planet, "the stock planet material");
    expect(route("Nebula.fx") == ShaderRoute::hand_adapter && route("Nebula.fxo") == ShaderRoute::hand_adapter,
           "NBE-01: the nebula effect is drawn on ordinary objects");
    expect(route("Skydome.fx") == ShaderRoute::environment
               && route("MeshGlossForStarfields.fxo") == ShaderRoute::environment
               && route("MeshGlossForStarfields.fx") == ShaderRoute::environment && route("Skydome.fxo") == ShaderRoute::environment,
           "the programs only a sky is drawn with, in either spelling");
    for (const ShaderRoute dropped : {ShaderRoute::unhandled, ShaderRoute::environment})
        expect(eawr::scene::is_dropped_on_objects(dropped), "an object loses such a surface");
    for (const ShaderRoute other : {ShaderRoute::hand_adapter, ShaderRoute::planet, ShaderRoute::missing_effect,
                                    ShaderRoute::intentional_skip, ShaderRoute::translated})
        expect(!eawr::scene::is_dropped_on_objects(other), "drawn, or left out on purpose");
    expect(route("Terrainwater.fxo") == ShaderRoute::unhandled, "a compiled name nothing draws stays unhandled");
    expect(route("MeshShadowVolume.fx") == ShaderRoute::intentional_skip
               && route("meshshadowvolume.fx") == ShaderRoute::intentional_skip,
           "the stencil shadow volume the renderer skips on purpose (its own predicate)");
    expect(route("RSkinShadowVolume.fxo") == ShaderRoute::intentional_skip
               && route("RSkinShadowVolume.fx") == ShaderRoute::intentional_skip
               && route("MeshShadowVolume.fxo") == ShaderRoute::intentional_skip,
           "the skinned and compiled shadow volume spellings are the same stencil geometry");
    expect(route("RSkinShadowVolumeX.fx") == ShaderRoute::unhandled, "a different name is not a shadow volume");
    expect(route("AnythingNew.fx", true) == ShaderRoute::missing_effect, "an absent effect file uses the built-in material");
    expect(route("alDefault.fx", true) == ShaderRoute::missing_effect,
           "the original game has no alDefault file, so its models keep the built-in material (CEM-30)");
    expect(route("AnythingNew.fx", false, true) == ShaderRoute::translated, "a natively translated program");
    expect(route("AnythingNew.fx") == ShaderRoute::unhandled, "a program nothing handles is unhandled");
    // UDE-01..04: helper geometry stays undrawn on purpose, in either spelling; a translation that admits it still draws it.
    for (const char* name : {"MeshSolidColor.fx", "meshcollision.FXO", "MeshLightVisualize.fx"})
        expect(route(name) == ShaderRoute::intentional_skip && route(name, false, true) == ShaderRoute::translated,
               std::string(name) + " is skipped on purpose");
    for (const char* name : {"MeshGlow.fx", "MeshBumpLight.fx", "MeshAlphaScroll.fx", "RSkinAlphaGloss.fx",
                             "MeshBumpReflectColorize.fx", "RSkinBumpReflectColorize.fx", "MeshBumpReflectColorize1.fx", "MeshHeat.fx",
                             "TerrainMeshBump.fx", "TerrainMeshGloss.fx",
                             "MeshBumpAlphaColorize.fx", "FSAMeshGlow.fx", "MeshAdditiveReflection.fx",
                             "alDefault.fx", "MeshBumpSpecColorize.fx", "stargate3.fx", "stargate3.fxo"})
        expect(route(name) == ShaderRoute::hand_adapter, std::string(name) + " has an adapter");
}

eawr::scene::Placement placement(const std::uint64_t ordinal, const std::string& object, const std::string& model,
                                 const std::vector<std::pair<std::string, bool>>& surfaces) {
    eawr::scene::Placement result;
    result.scene_ordinal = ordinal;
    result.object_id = object;
    result.model_path = model;
    for (const auto& [shader, supported] : surfaces) {
        eawr::scene::Surface surface;
        surface.shader = shader;
        surface.supported = supported;
        result.surfaces.push_back(std::move(surface));
    }
    return result;
}

void dropped_layer_contracts() {
    const auto ship = placement(1, "VV_DREAD", "data/art/models/vv_dread.alo",
                                {{"InventedHull.fx", false}, {"MeshGloss.fx", true}, {"MeshShadowVolume.fx", false}});
    const auto twin = placement(2, "VV_DREAD", "data/art/models/vv_dread.alo",
                                {{"InventedHull.fx", false}, {"InventedHull.fx", false}});
    const auto frigate = placement(3, "VV_FRIGATE", "data/art/models/vv_frigate.alo", {{"inventedlamp.fx", false}});
    const std::array<const eawr::scene::Placement*, 4> drawn{&ship, &twin, &frigate, nullptr};
    const auto dropped = eawr::scene::dropped_layers(drawn);
    expect(dropped.surfaces == 5 && dropped.unhandled_surfaces == 4, "supported surfaces are not dropped; shadow volumes are not a gap");
    expect(dropped.by_shader.size() == 3, "one group per shader, case-insensitively");
    if (dropped.by_shader.size() == 3) {
        const auto& reflect = dropped.by_shader[0];
        expect(reflect.shader == "InventedHull.fx" && reflect.surfaces == 3 && reflect.placements == 2
                   && reflect.route == ShaderRoute::unhandled && reflect.object_type == "VV_DREAD"
                   && reflect.model_path == "data/art/models/vv_dread.alo",
               "the largest group first, counting surfaces and placements separately");
        expect(dropped.by_shader[1].shader == "inventedlamp.fx" && dropped.by_shader[2].shader == "MeshShadowVolume.fx"
                   && dropped.by_shader[2].route == ShaderRoute::intentional_skip,
               "ties order by name; the shadow volume keeps its intentional route");
    }
    const std::string json = eawr::scene::dropped_layers_json(dropped);
    expect(json.find("\"unhandled_surfaces\": 4") != std::string::npos && json.find("\"route\": \"intentional_skip\"") != std::string::npos,
           "the JSON carries the totals and the routes");
    const std::string summary = eawr::scene::dropped_layers_summary(dropped);
    expect(summary.find("5 dropped surfaces (4 unhandled)") == 0 && summary.find("InventedHull.fx x3") != std::string::npos,
           "the log line names the count and the groups");
    expect(eawr::scene::dropped_layers_summary({}) == "no dropped surfaces", "an empty result says so");

    // A sky effect on an object is a gap like any other, and keeps its own route in the list.
    const auto prop = placement(4, "GLOBE", "data/art/models/globe.alo",
                                {{"Skydome.fx", false}, {"MeshGlossForStarfields.fxo", false}, {"Nebula.fx", true}});
    const std::array<const eawr::scene::Placement*, 1> globe{&prop};
    const auto sky = eawr::scene::dropped_layers(globe);
    expect(sky.surfaces == 2 && sky.unhandled_surfaces == 2 && sky.by_shader.size() == 2
               && sky.by_shader[0].route == ShaderRoute::environment && sky.by_shader[1].route == ShaderRoute::environment,
           "sky-only surfaces on an object are counted and listed");
    expect(eawr::scene::dropped_layers_summary(sky).find("Skydome.fx x1 [environment]") != std::string::npos, "the log line names them");
}

void write_file(const std::filesystem::path& path, const Bytes& data) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void lod_contracts() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-lod-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write_file(root / "art/shaders/MeshGloss.fxo", Bytes(4, std::byte{1}));
    write_file(root / "art/shaders/MeshAdditive.fxo", Bytes(4, std::byte{1}));
    // Two authored levels and one untagged mesh: full detail draws the highest level, the untagged mesh always draws.
    write_file(root / "art/models/lod_ship.alo",
               model({mesh("Hull_LOD0", true, {"MeshGloss.fx"}), mesh("Hull_LOD1", true, {"MeshAdditive.fx"}),
                      mesh("Lamps", true, {"MeshGloss.fx"})}));
    const std::array mounts{eawr::vfs::MountSpec{"base", root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "LOD fixture mounts");
    if (!mounted) { std::filesystem::remove_all(root); return; }
    const auto every = eawr::scene::audit_model_shaders(mounted.value());
    const auto full = eawr::scene::audit_model_shaders(mounted.value(), nullptr, false, 1.0F);
    const auto lowest = eawr::scene::audit_model_shaders(mounted.value(), nullptr, false, 0.0F);
    expect(every.visible_meshes == 3, "the default counts every level");
    expect(full.visible_meshes == 2 && full.by_route.at(ShaderRoute::hand_adapter) == 2,
           "full mesh detail counts the highest level and the untagged mesh");
    expect(lowest.visible_meshes == 2, "the lowest setting counts level zero and the untagged mesh");
    std::filesystem::remove_all(root);
}

void audit_contracts() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-audit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto mod = root / "mod";
    const auto base = root / "base";
    // The effect files the base and mod ship: a name with a file is a real effect; a name without one is the built-in route.
    write_file(base / "art/shaders/MeshGloss.fxo", Bytes(4, std::byte{1}));
    write_file(base / "art/shaders/InventedHull.fxo", Bytes(4, std::byte{1}));
    write_file(base / "art/shaders/InventedLamp.fxo", Bytes(4, std::byte{1}));
    write_file(base / "art/shaders/MeshAdditive.fxo", Bytes(4, std::byte{1}));
    // The mod's ship hides one glow layer and names an effect with no file; its sibling repeats the reflect shader.
    write_file(mod / "art/models/vong_ship.alo",
               model({mesh("Hull", true, {"MeshGloss.fx", "InventedHull.fx"}),
                      mesh("Lamps", true, {"InventedLamp.fx", "NoFileEffect.fx"}), mesh("Hidden", false, {"InventedLamp.fx"})}));
    write_file(mod / "art/models/vong_ship_b.alo", model({mesh("Hull", true, {"InventedHull.fx"})}));
    // A base model shadows nothing; its own unhandled name is attributed to the base layer.
    write_file(base / "art/models/rock.alo", model({mesh("Rock", true, {"InventedLamp.fx", "MeshAdditive.fx"})}));
    // A model cut short: the header scan stops, the model counts as unreadable and is never decoded whole.
    {
        Bytes whole = model({mesh("Rock", true, {"MeshGlow.fx"})});
        whole.resize(whole.size() - 20);
        write_file(base / "art/models/cut.alo", whole);
    }
    // The mod overrides the base's ship: only the mod's bytes count.
    write_file(base / "art/models/vong_ship.alo", model({mesh("Hull", true, {"InventedLamp.fx"})}));
    const std::array mounts{eawr::vfs::MountSpec{"the-mod", mod, "data", {}}, eawr::vfs::MountSpec{"base", base, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "audit fixture mounts");
    if (!mounted) { std::filesystem::remove_all(root); return; }

    const auto audit = eawr::scene::audit_model_shaders(mounted.value());
    expect(audit.models_scanned == 4 && audit.models_unreadable == 1, "the four winning models are scanned; the cut one is unreadable");
    expect(audit.visible_meshes == 7, "hidden meshes are not counted");
    expect(audit.by_route.at(ShaderRoute::hand_adapter) == 2, "MeshGloss and MeshAdditive route to adapters");
    expect(audit.by_route.at(ShaderRoute::missing_effect) == 1, "the name with no effect file uses the built-in material");
    expect(audit.unhandled.size() == 3, "reflect and glow in the mod, glow in the base");
    if (audit.unhandled.size() == 3) {
        const auto& first = audit.unhandled[0];
        expect(first.layer == "base" && first.shader == "InventedLamp.fx" && first.meshes == 1 && first.models == 1,
               "layers sort by name; the base glow layer is attributed to the base");
        const auto& reflect = audit.unhandled[1];
        expect(reflect.layer == "the-mod" && reflect.shader == "InventedHull.fx" && reflect.meshes == 2
                   && reflect.models == 2 && reflect.example_model.find("vong_ship") != std::string::npos,
               "the mod's reflect layers count meshes and models separately");
        expect(audit.unhandled[2].shader == "InventedLamp.fx" && audit.unhandled[2].layer == "the-mod"
                   && audit.unhandled[2].meshes == 1, "a hidden layer does not count");
    }

    const auto census = eawr::scene::audit_model_shaders(mounted.value(), nullptr, true);
    std::uint64_t census_meshes = 0;
    bool found_adapter = false;
    bool found_missing = false;
    bool found_omitted = false;
    for (const auto& entry : census.routes) {
        census_meshes += entry.use.meshes;
        if (entry.use.shader == "MeshGloss.fx")
            found_adapter = entry.route == ShaderRoute::hand_adapter && entry.use.meshes == 1 && entry.use.models == 1;
        if (entry.use.shader == "InventedHull.fx")
            found_omitted = entry.route == ShaderRoute::unhandled && entry.use.meshes == 2 && entry.use.models == 2;
        if (entry.use.shader == "NoFileEffect.fx")
            found_missing = entry.route == ShaderRoute::missing_effect && entry.use.meshes == 1;
    }
    expect(audit.routes.empty(), "ordinary audits do not retain census entries");
    expect(census_meshes == census.visible_meshes && found_adapter && found_missing && found_omitted,
           "opt-in census counts handled and missing effects as well as unhandled uses");

    const auto translated = eawr::scene::audit_model_shaders(
        mounted.value(), [](const std::string_view shader) { return shader == "InventedLamp.fx"; });
    expect(translated.unhandled.size() == 1 && translated.unhandled[0].shader == "InventedHull.fx",
           "a translated program is no longer unhandled");
    // The route never decides which meshes exist: the stored-hidden "Hidden" mesh uses the admitted shader too, and it stays out of
    // both routes' counts. Only the two visible uses (the mod's Lamps and the base rock) are translated.
    const auto translated_census = eawr::scene::audit_model_shaders(
        mounted.value(), [](const std::string_view shader) { return shader == "InventedLamp.fx"; }, true);
    expect(translated.visible_meshes == audit.visible_meshes && translated_census.visible_meshes == audit.visible_meshes,
           "admitting a shader changes no mesh's visibility");
    expect(translated.by_route.at(ShaderRoute::translated) == 2,
           "a hidden mesh with an admitted translated shader is not counted as translated");
    std::uint64_t translated_uses = 0;
    for (const auto& entry : translated_census.routes)
        if (entry.route == ShaderRoute::translated) translated_uses += entry.use.meshes;
    expect(translated_uses == 2, "the census agrees: two visible translated uses, the hidden one absent");

    const auto notes = eawr::scene::shader_audit_notes(audit);
    expect(notes.size() == 3, "one note per unhandled layer and shader");
    if (notes.size() == 3) {
        expect(notes[1].code == "EAWR-LOAD-2000" && notes[1].layer.mod_id == "the-mod" && notes[1].object == "InventedHull.fx"
                   && notes[1].action == eawr::core::LoadAction::skipped_object
                   && notes[1].classification == eawr::core::LoadCategory::unknown_degrade
                   && notes[1].file.find("vong_ship") != std::string::npos,
               "the note names the layer, shader, action and an example model");
    }
    std::filesystem::remove_all(root);
}

// EAWR-LOAD-2002: an effect only skies are drawn with, on an ordinary object.
void sky_effect_contracts() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-sky-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto mod = root / "mod";
    const auto base = root / "base";
    for (const char* name : {"Skydome", "MeshGloss", "MeshGlossForStarfields", "Nebula"})
        write_file(base / "art/shaders" / (std::string(name) + ".fxo"), Bytes(4, std::byte{1}));
    write_file(base / "art/models/sky.alo", model({mesh("Dome", true, {"Skydome.fx"})}));
    write_file(mod / "art/models/globe.alo", model({mesh("Hull", true, {"MeshGloss.fx"}), mesh("Dome", true, {"skydome.fx", "Skydome.fx"}),
                                                    mesh("Hidden", false, {"MeshGlossForStarfields.fxo"})}));
    write_file(mod / "art/models/globe_b.alo", model({mesh("Dome", true, {"Skydome.fxo"}), mesh("Stars", true, {"MeshGlossForStarfields.fxo"})}));
    write_file(mod / "art/models/backdrop.alo", model({mesh("Dome", true, {"Skydome.fx"}), mesh("Cloud", true, {"Nebula.fx"})}));
    const std::array mounts{eawr::vfs::MountSpec{"the-mod", mod, "data", {}}, eawr::vfs::MountSpec{"base", base, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "sky effect fixture mounts");
    if (!mounted) { std::filesystem::remove_all(root); return; }
    const auto audit = eawr::scene::audit_model_shaders(mounted.value());
    expect(audit.unhandled.empty() && audit.by_route.at(ShaderRoute::environment) == 6 && audit.sky_uses.size() == 5,
           "one use per model and shader; a hidden mesh is none");

    const auto object = [](const std::string& id, const std::string& type, const std::string& tag, const std::string& name) {
        eawr::data::Definition definition;
        definition.id = id;
        definition.type_name = type;
        definition.namespace_winner = true;
        eawr::data::XmlNode child;
        child.name = tag;
        child.raw_text = name;
        definition.root.children.push_back(std::move(child));
        return definition;
    };
    std::vector<eawr::data::Definition> definitions{
        object("SKY", "LandPrimarySkydome", "Land_Model_Name", "sky.alo"), object("GLOBE", "SpaceProp", "Space_Model_Name", " Globe.ALO "),
        object("GLOBE_TWIN", "SpaceProp", "Space_Model_Name", "globe.alo"), object("GLOBE_B", "Props_Generic", "land_model_name", "globe_b.alo"),
        object("CLOUD", "SpaceProp", "Space_Model_Name", "backdrop.alo"), object("MAP_BODY", "Planet", "Galactic_Model_Name", "sky.alo")};
    definitions.push_back(object("LOST", "SpaceProp", "Space_Model_Name", "sky.alo"));
    definitions.back().namespace_winner = false;
    const auto models = eawr::scene::object_model_types(definitions);
    expect(models == std::map<std::string, std::string>{{"backdrop", "CLOUD"}, {"globe", "GLOBE"}, {"globe_b", "GLOBE_B"}},
           "the land and space models of objects that are no skies, the first object of each");

    const auto notes = eawr::scene::sky_effect_notes(audit, models);
    // Skydome.fx and Skydome.fxo are two spellings, as in the audit's other lists; the backdrop and the plain sky give no note.
    expect(notes.size() == 3, "one note per layer and spelling");
    bool named = false;
    for (const auto& note : notes) {
        expect(note.code == "EAWR-LOAD-2002" && note.layer.mod_id == "the-mod"
                   && note.action == eawr::core::LoadAction::skipped_object
                   && note.classification == eawr::core::LoadCategory::unknown_degrade,
               "every note names the mod layer and that a part is left out");
        named = named || (note.object == "Skydome.fx" && note.effective_value.find("2 visible mesh layers in 1 object models") != std::string::npos
                          && note.message.find("GLOBE,") != std::string::npos);
    }
    expect(named, "the note counts the object's meshes and names the object");
    expect(eawr::scene::sky_effect_notes(audit, {}).empty(), "a sky that no object uses gives no note");
    std::filesystem::remove_all(root);
}

// EAWR-LOAD-2001: a mod's own version of an effect the standard adapter draws, which nobody checked it against.
void changed_effect_contracts() {
    using eawr::testing::CompiledEffect;
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-changed-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto mod = root / "mod";
    const auto base = root / "base";
    const Bytes invented = CompiledEffect{}.bytes();
    for (const char* name : {"MeshGloss", "MeshAlpha", "Tree"}) write_file(base / "art/shaders" / (std::string(name) + ".fxo"), invented);
    for (const char* name : {"MeshGloss", "MeshGlow", "InventedHull"}) write_file(mod / "art/shaders" / (std::string(name) + ".fxo"), invented);
    write_file(mod / "art/shaders/Tree.fxo", Bytes(4, std::byte{1})); // not a compiled effect
    write_file(mod / "art/models/ship.alo",
               model({mesh("Hull", true, {"MeshGloss.fx", "MeshGloss.fxo", "MeshAlpha.fx", "Tree.fx", "MeshGlow.fx", "InventedHull.fx"}),
                      mesh("Hidden", false, {"MeshGloss.fx"})}));
    write_file(base / "art/models/rock.alo", model({mesh("Rock", true, {"meshgloss.fx"})}));
    const std::array mounts{eawr::vfs::MountSpec{"the-mod", mod, "data", {}}, eawr::vfs::MountSpec{"base", base, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "changed effect fixture mounts");
    if (!mounted) { std::filesystem::remove_all(root); return; }
    const std::vector<std::string> stock{"expansion", "base"};
    const auto audit = eawr::scene::audit_model_shaders(mounted.value(), nullptr, true);
    const auto changed = eawr::scene::changed_effects(mounted.value(), audit, stock);
    // MeshAlpha is the base game's own file, InventedHull has no adapter of ours.
    expect(changed.size() == 3, "the mod's versions of effects that a standard adapter draws are reported");
    if (changed.size() == 3) {
        expect(changed[0].layer == "the-mod" && changed[0].file == "data/art/shaders/meshgloss.fxo" && changed[0].meshes == 3
                   && changed[0].fingerprint == "e8f719f9a6deabb9", "both spellings and every layer's meshes count");
        expect(changed[1].file == "data/art/shaders/meshglow.fxo" && changed[2].file == "data/art/shaders/tree.fxo"
                   && changed[2].fingerprint.empty(), "a file that cannot be read counts as not checked");
    }
    const auto notes = eawr::scene::changed_effect_notes(changed, eawr::scene::TranslationPolicy::off);
    expect(notes.size() == 3 && notes[0].code == "EAWR-LOAD-2001" && notes[0].layer.mod_id == "the-mod"
               && notes[0].action == eawr::core::LoadAction::accepted
               && notes[0].classification == eawr::core::LoadCategory::unknown_degrade
               && notes[0].effective_value == "drawn with the standard shader: 3 visible mesh layers",
           "one note names the effect, the layer and how much it draws");
    const auto translated = eawr::scene::changed_effect_notes(changed, eawr::scene::TranslationPolicy::gaps);
    expect(translated.size() == 3 && translated[0].effective_value.starts_with("drawn from the mod's file"), "with the translation on it says so");
    const std::vector<std::string> all{"the-mod", "base"};
    expect(eawr::scene::changed_effects(mounted.value(), audit, all).empty(), "a stock layer's own file is never a change");
    std::filesystem::remove_all(root);
}

// CEV-05..08: the table of checked versions, and what is asked of it.
void checked_effect_contracts() {
    const auto table = eawr::scene::checked_effects();
    expect(!table.empty(), "there are checked versions");
    for (std::size_t i = 0; i < table.size(); ++i) {
        const auto& row = table[i];
        const std::string name = std::string(row.effect) + " " + eawr::assets::to_hex(row.content);
        if (i != 0U) expect(std::pair(table[i - 1U].effect, table[i - 1U].content) < std::pair(row.effect, row.content), name + ": sorted, each once");
        const ShaderRoute route = eawr::scene::shader_route(std::string(row.effect) + ".fx", false);
        expect(route == ShaderRoute::hand_adapter || route == ShaderRoute::planet || route == ShaderRoute::environment,
               name + ": only an effect that one of our own shaders draws has a line");
        expect(row.difference >= 0.0F && (row.difference <= 1.0F || !row.known.empty()), name + ": a visible difference is explained");
        expect(eawr::scene::find_checked_effect(std::string(row.effect) + ".FXO", row.content) == &row, name + ": found in any spelling");
        expect(!eawr::scene::find_checked_effect(row.effect, row.content ^ 1U), name + ": and only with its own content");
    }
    expect(!eawr::scene::find_checked_effect("InventedHull.fx", table[0].content), "another effect of the same content was not checked");
    // CEV-09: every line that is not proven stands here by name. The translation may go on by default only with the ones that are.
    std::string open;
    for (const auto& row : table) if (row.against == eawr::scene::CheckedAgainst::unproven) {
        open += std::string(row.effect) + " " + eawr::assets::to_hex(row.content) + "; ";
        expect(row.known.find("(#") != std::string_view::npos, std::string(row.effect) + ": a line that is not proven names its ticket");
    }
    expect(open.empty(), "the lines that are not proven: " + open);

    // CEV-10: the same for the versions ours draws wrong and the translator cannot draw. They go when it can.
    std::string gaps;
    for (const auto& row : table) if (row.against == eawr::scene::CheckedAgainst::known_gap) {
        gaps += std::string(row.effect) + " " + eawr::assets::to_hex(row.content) + "; ";
        expect(row.known.find("(#") != std::string_view::npos, std::string(row.effect) + ": a known gap names its ticket");
    }
    expect(gaps == "meshheat 3d81e33f6c6f3bd9; meshheat ee68566920d4bc52; ", "the known gaps: " + gaps);

    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-checked-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (const char* name : {"MeshGloss.fxo", "MeshGloss.fx", "InventedHull.fxo", "MeshShadowVolume.fxo"})
        write_file(root / "art/shaders" / name, Bytes(4, std::byte{1}));
    write_file(root / "art/shaders/Terrain/TerrainMeshGloss.fx", Bytes(4, std::byte{1}));
    const std::array mounts{eawr::vfs::MountSpec{"base", root, "data", {}}};
    if (auto mounted = eawr::vfs::Vfs::mount(mounts)) {
        const std::vector<std::string> names{"TerrainMeshGloss.fx", "MeshGloss.fx", "meshgloss.FXO", "InventedHull.fx", "MeshShadowVolume.fx", "Tree.fx"};
        const auto ours = eawr::scene::own_shader_effects(mounted.value(), names);
        expect(ours.size() == 2 && ours[0].file && ours[0].file->canonical_path == "data/art/shaders/terrain/terrainmeshgloss.fx"
                   && ours[1].file && ours[1].file->canonical_path == "data/art/shaders/meshgloss.fxo",
               "each file once, the compiled one first; no file, no own shader or no picture: left out");
        expect(ours.size() == 2 && !eawr::scene::read_effect_version(mounted.value(), *ours[1].file), "a file that is no effect has no version");
        expect(ours.size() == 2 && eawr::scene::read_effect_version(mounted.value(), *ours[0].file).has_value(), "a source text always has one");
        if (ours.size() == 2) {
            expect(!ours[0].checked(), "without a version it is not checked");
            const auto refused = eawr::scene::unchecked_effect_line(ours[0], "source_effect");
            expect(refused == "TerrainMeshGloss.fx: the file from base cannot be read or described; it is not translated (source_effect), "
                              "so the game's own shader draws it", "the log line says what draws it: " + refused);
            auto other = ours[0];
            other.version = eawr::assets::EffectVersion{1U, 0U};
            expect(!other.checked(), "nor with an unknown one");
            expect(eawr::scene::unchecked_effect_line(other, "") == "TerrainMeshGloss.fx: version 0000000000000001 from base is not one the "
                   "game's own shader was checked against; the translation draws it from the file", "and which version it is");
        }
    } else expect(false, "checked effect fixture mounts");
    std::filesystem::remove_all(root);
}
// SAC-12: which policy tries which surface. `off` none, `all` every one, `gaps` only what no other route draws.
void translation_policy_contracts() {
    using eawr::scene::TranslationPolicy;
    using eawr::scene::parse_translation_policy;
    using eawr::scene::translation_tries;
#ifdef _WIN32
    expect(eawr::scene::default_translation_policy == TranslationPolicy::gaps, "a player gets the translation without a switch");
#else
    expect(eawr::scene::default_translation_policy == TranslationPolicy::off, "no translator outside Windows");
#endif
    expect(parse_translation_policy("--eawr-shader-translation") == TranslationPolicy::all, "the bare switch still means every effect");
    expect(parse_translation_policy("--eawr-shader-translation=gaps") == TranslationPolicy::gaps
               && parse_translation_policy("--eawr-shader-translation=all") == TranslationPolicy::all
               && parse_translation_policy("--eawr-shader-translation=off") == TranslationPolicy::off, "the three named values");
    expect(!parse_translation_policy("--eawr-shader-translation=some") && eawr::scene::is_translation_argument("--eawr-shader-translation=some"),
           "an unknown value is the switch without a policy");
    expect(!parse_translation_policy("--eawr-shader-translations") && !eawr::scene::is_translation_argument("--eawr-shader-translations"),
           "a longer name is another argument");
    // One effect per route shader_route knows, then two only a mod ships; the last takes its answer from the file being absent.
    struct Case final { const char* shader; bool missing; bool gap; };
    for (const Case& item : {Case{"MeshGloss.fx", false, false}, Case{"MeshAlpha.fxo", false, false}, Case{"Planet.fx", false, false},
                             Case{"Nebula.fx", false, false}, Case{"Skydome.fx", false, false}, Case{"MeshShadowVolume.fx", false, false}, Case{"InventedHull.fx", false, true},
                             Case{"INVENTEDHULL.FXO", false, true}, Case{"InventedHull.fx", true, false}}) {
        const std::string name = std::string(item.shader) + (item.missing ? " (file absent)" : "");
        expect(!translation_tries(TranslationPolicy::off, item.shader, item.missing), name + ": off tries nothing");
        expect(translation_tries(TranslationPolicy::all, item.shader, item.missing), name + ": all tries everything");
        expect(translation_tries(TranslationPolicy::gaps, item.shader, item.missing) == item.gap, name + ": gaps tries only a gap");
        expect(item.gap == (eawr::scene::shader_route(item.shader, item.missing) == ShaderRoute::unhandled), name + ": the gap is shader_route's");
    }
    for (const char* name : {"MeshSolidColor.fx", "meshcollision.FXO", "MeshLightVisualize.fx"})
        expect(eawr::scene::is_undrawn_effect(name) && !translation_tries(TranslationPolicy::gaps, name, false)
                   && translation_tries(TranslationPolicy::all, name, false),
               std::string(name) + " stays undrawn in gaps");
    expect(!eawr::scene::is_undrawn_effect("InventedHull.fx"), "any other name is not held back");
}

// CEV-11: the one search for the file a name means.
void effect_file_contracts() {
    using eawr::assets::effect_file_candidates;
    using eawr::assets::effect_file_name;
    const std::vector<std::string> places{"data/art/shaders/ground.fxo", "data/art/shaders/terrain/ground.fxo",
                                          "data/art/shaders/ground.fx", "data/art/shaders/terrain/ground.fx"};
    for (const char* name : {"Ground.fx", "GROUND.FXO", "ground", "Ground.old.fx"})
        expect(effect_file_candidates(name) == places, std::string(name) + ": the shader folder, then its terrain folder, compiled files first");
    expect(effect_file_candidates("Terrain\\Ground.fx").front() == "data/art/shaders/terrain/ground.fxo", "a folder in the name is kept");
    expect(effect_file_candidates("Data/Art/Shaders/Ground.fx") == std::vector<std::string>{"data/art/shaders/ground.fxo", "data/art/shaders/ground.fx"},
           "a whole path means itself");
    expect(effect_file_candidates("").empty() && effect_file_candidates("../Ground.fx").empty(), "what is no path has no file");
    expect(effect_file_name("data/art/shaders/terrain/ground.fxo") == "ground" && effect_file_name("data/art/shaders/ground") == "ground"
               && effect_file_name("data/art/shaders/engine/ground.fxo").empty() && effect_file_name("data/art/ground.fxo").empty(),
           "and back to the name a material says");
}

// CEV-06, SAC-13: what the mounted effect files alone leave to the translation.
void survey_contracts() {
    using eawr::testing::CompiledEffect;
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shader-survey-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto mod = root / "mod/art/shaders", base = root / "base/art/shaders";
    CompiledEffect for_models;
    for_models.engine_note = "_alamo_Vertex_Proc";
    const Bytes plain = CompiledEffect{}.bytes(), posed = for_models.bytes();
    for (const char* name : {"MeshGloss.fxo", "MeshCollision.fxo", "Ground.fxo", "engine/Screen.fxo"}) write_file(base / name, plain);
    // The last three say they are for models too, but no surface needs them from the translation, whoever brings the file.
    for (const char* name : {"Posed.fxo", "MeshOccludedUnit.fxo", "RSkinOccludedUnit.fxo", "FillRateTest.fxo"}) write_file(base / name, posed);
    write_file(mod / "RSkinOccludedUnit.fxo", posed);
    for (const char* name : {"Hull.fxo", "SourceOnly.fx", "Terrain/Tree.fxo", "engine/Pass.fxo"}) write_file(mod / name, Bytes(4, std::byte{1}));
    write_file(mod / "Hull.fx", Bytes(4, std::byte{1}));
    write_file(mod / "Ground.fxo", plain);
    write_file(mod / "Posed.fxo", posed);
    write_file(mod / "Planet.fxo", Bytes(4, std::byte{1}));
    std::filesystem::resize_file(mod / "Planet.fxo", eawr::assets::max_effect_file + 1U);
    const std::array mounts{eawr::vfs::MountSpec{"the-mod", root / "mod", "data", {}}, eawr::vfs::MountSpec{"base", root / "base", "data", {}}};
    const auto survey = [](const std::span<const eawr::vfs::MountSpec> layers) {
        auto mounted = eawr::vfs::Vfs::mount(layers);
        expect(static_cast<bool>(mounted), "survey fixture mounts");
        return mounted ? eawr::scene::survey_effects(mounted.value()) : eawr::scene::EffectSurvey{};
    };
    const auto found = survey(mounts);
    expect(found.gaps == std::vector<std::string>{"data/art/shaders/hull.fxo", "data/art/shaders/posed.fxo", "data/art/shaders/sourceonly.fx"},
           "a gap is an effect without a route that only the mod has, or that says it is for models; a skipped one and the engine's own are none");
    std::string unchecked;
    for (const auto& effect : found.unchecked) unchecked += effect.shader + (effect.version ? " " : "- ");
    expect(unchecked == "meshgloss.fx planet.fx- tree.fx- ", "our own shaders' effects in versions nobody checked; a file above the limit has none: " + unchecked);
    expect(!found.unchecked.empty() && found.unchecked.back().place() == "data/art/shaders/terrain/tree.fxo", "the file keeps its folder");
    expect(found.files_read == 5U, "each file is looked at once");
    const auto stock = survey(std::span(mounts).last(1U));
    expect(stock.gaps.empty() && stock.unchecked.size() == 1U, "without a mod there is no gap; the game's own files are looked at all the same");

    // Every start reads the content: a changed file of the same size and time is noticed.
    const auto file = base / "MeshGloss.fxo";
    expect(found.filters.empty(), "MT-10: no request leaves the renderer's filters alone");
    write_file(file, CompiledEffect{.filter = 3U, .filter_state = 170U}.bytes());
    const auto sharp = survey(mounts);
    const auto request = sharp.filters.find("MeshGloss.fx");
    expect(sharp.files_read == found.files_read && sharp.filters.size() == 1U
               && request != sharp.filters.end() && request->second == std::vector<std::string>{"Base"},
           "MT-10: the effect survey hands over exactly the requested texture in the same read");
    write_file(file, plain);
    const auto time = std::filesystem::last_write_time(file);
    write_file(file, CompiledEffect{.literal = 0.75F}.bytes());
    std::filesystem::last_write_time(file, time);
    const auto changed = survey(mounts);
    expect(std::filesystem::file_size(file) == plain.size() && !changed.unchecked.empty() && !found.unchecked.empty()
               && changed.unchecked[0].version != found.unchecked[0].version, "size and time alone decide nothing");

    // The audit can explain a skipped effect only once a visible mesh has named it.
    write_file(base / "Terrain/InventedPool.fxo", plain);
    write_file(base / "Terrain/Posed.fxo", plain); // the marked top-level copy wins
    write_file(mod / "InventedMist.fxo", plain); // a mod-only effect needs no marker
    write_file(mod / "artless.fxo", Bytes(4, std::byte{1}));
    write_file(base / "artless.fxo", plain); // the winning file is unreadable as an effect
    write_file(root / "mod/art/models/pond.alo",
               model({mesh("Pond", true, {"InventedPool.fxo", "Posed.fx", "InventedMist.fx", "artless.fx", "Ground.fx"})}));
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "surface report fixture mounts");
    if (mounted) {
        const auto audit = eawr::scene::audit_model_shaders(mounted.value(), nullptr, true);
        const auto notes = eawr::scene::shader_audit_notes(audit);
        expect(notes.size() == 5U, "each unhandled surface keeps its load note");
        unsigned explained = 0;
        for (const auto& note : notes) {
            if (note.message.find("vertex-program marker") == std::string::npos) continue;
            ++explained;
            expect(note.file.find("pond.alo") != std::string::npos
                       && ((note.object == "InventedPool.fxo" && note.message.find("data/art/shaders/terrain/inventedpool.fxo") != std::string::npos)
                           || (note.object == "Ground.fx" && note.message.find("data/art/shaders/ground.fxo") != std::string::npos)),
                   "the reason names the model and the winning effect, including a mod override of a game file");
        }
        expect(explained == 2U, "only readable game effects without the marker get the SAC-13 explanation");
    }
    std::filesystem::remove_all(root);
}

} // namespace

int main() {
    scan_contracts();
    route_contracts();
    dropped_layer_contracts();
    audit_contracts();
    lod_contracts();
    sky_effect_contracts();
    changed_effect_contracts();
    checked_effect_contracts();
    translation_policy_contracts();
    effect_file_contracts();
    survey_contracts();
    if (failures != 0) { std::cerr << failures << " shader route check(s) failed\n"; return 1; }
    std::cout << "shader route contracts passed\n";
    return 0;
}
