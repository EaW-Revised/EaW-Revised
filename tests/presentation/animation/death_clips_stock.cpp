#include "eawr/assets/assets.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/check.hpp"
#include "../../support/env.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
} // namespace

int main() {
    using namespace eawr;
    using namespace sim::tactical;
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));

    // UA-07. Check each group independently of the order of its alternatives.
    testing::Checker checks;
    namespace anim = presentation::animation;
    std::set<std::string> covered, bodies;
    for (const auto& definition : loaded.catalog.definitions()) {
        if (definition.category != data::Category::game_object || !definition.namespace_winner) continue;
        const auto object = loaded.catalog.resolve(definition.id, data::Category::game_object);
        if (!object || (!core::iequals(object.value().type_name, "GroundInfantry")
            && !core::iequals(object.value().single_text("movementclass"), "Infantry"))) continue;
        bodies.insert(definition.id);
        std::vector<std::string> entries;
        std::map<std::string, std::set<std::string>> groups;
        for (const auto& field : object.value().values) {
            if (!core::iequals(field.value.name, "Death_Clone")) continue;
            const auto& row = entries.emplace_back(field.value.raw_text);
            const auto comma = row.find(',');
            if (comma == std::string::npos) continue;
            groups[core::to_lower(core::trim_view(row.substr(0, comma)))].insert(
                core::trim(row.substr(comma + 1), core::xml_whitespace));
        }
        for (const auto& [key, choices] : groups) {
            const auto kind = damage_kind(key);
            const auto selected = presentation::animation::death_clone_type(entries,
                kind == DamageKind::unspecified ? std::string_view(key) : damage_kind_name(kind));
            checks.check(selected && choices.contains(*selected), definition.id + " " + key, std::cerr);
            covered.insert(key);
            bodies.insert(choices.begin(), choices.end());
        }
        for (const auto kind : {DamageKind::unspecified, DamageKind::fire, DamageKind::force_lightning,
                               DamageKind::force_whirlwind, DamageKind::eat, DamageKind::crush, DamageKind::infection}) {
            const auto name = damage_kind_name(kind);
            checks.check(damage_kind(name) == kind, "damage kind round trip", std::cerr);
            if (groups.contains(name.empty() ? "damage_normal" : core::to_lower(name)) || groups.contains("damage_misc")) continue;
            const auto fallback = presentation::animation::death_leftover_type(entries, definition.id, true, true, true, false, name);
            checks.check(fallback == definition.id, definition.id + " uses its own body for " + std::string(name), std::cerr);
        }
    }
    // Check the union of all damage-specific bodies and own-model fallbacks. A
    // file name alone does not prove a clip can pose this particular skeleton.
    const auto exists = [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); };
    std::map<std::pair<std::string, std::string>, bool> bindings;
    std::set<std::string> animated;
    for (const auto& body : bodies) {
        const auto object = loaded.catalog.resolve(body, data::Category::game_object);
        checks.check(static_cast<bool>(object), "resolve death body " + body, std::cerr);
        if (!object) continue;
        const auto tag = [&](std::string_view key) {
            const auto* field = object.value().value(key);
            return field ? core::trim(field->value.raw_text) : std::string{};
        };
        auto model = tag("Land_Model_Name");
        if (model.empty()) model = tag("Model_Name");
        if (model.empty()) continue; // An explosion without a model has no bones.
        model = "data/art/models/" + core::to_lower(model);
        const auto declared = tag("Specific_Death_Anim_Type");
        const auto type = anim::clip_type_index(declared);
        checks.check(declared.empty() || type.has_value(), "death clip type for " + body, std::cerr);
        const auto selected = type.value_or(anim::clip_types::die);
        const auto paths = anim::model_clip_paths(model, selected, exists, tag("Land_Model_Anim_Override_Name"));
        if (paths.empty()) {
            // UA-08 allows a body without an animation. Record these separately
            // from failures to decode or bind an animation that does exist.
            std::cout << "No authored " << anim::clip_type_names[selected] << " for " << body << " (" << model << ")\n";
            continue;
        }
        bool selectable = true;
        const auto index = tag("Specific_Death_Anim_Index");
        if (!index.empty() && index != "65535") {
            const auto requested = static_cast<std::uint32_t>(std::stoul(index));
            const auto variant = anim::death_clip_variant(paths.size(), requested, 0);
            if (core::iequals(body, "Dark_Trooper_PhaseIII")) {
                // UA-08. This vehicle moves as infantry. Its only DIE is 00, but
                // the type requests 01 and removes the body if it cannot start.
                checks.check(paths.size() == 1 && requested == 1 && !variant
                    && anim::death_start(variant.has_value(), core::iequals(tag("Remove_Upon_Death"), "true"))
                        == anim::DeathStart::removed, "Phase III removes its unavailable variant", std::cerr);
                selectable = false;
                std::cout << "Unavailable death variant for " << body << '\n';
            } else {
                checks.check(variant && *variant == requested, "death variant for " + body, std::cerr);
            }
        }
        for (const auto& path : paths) {
            const auto [binding, inserted] = bindings.try_emplace(std::make_pair(model, path), false);
            if (!inserted) {
                selectable = selectable && binding->second;
                continue;
            }
            const auto mesh = take(assets::load_model(filesystem, model));
            const auto clip = take(assets::load_animation(filesystem, path));
            const auto player = anim::Player::create(mesh, &clip);
            // UA-14. The stock Force clips have fewer tracks than this
            // indigenous model needs. Binding them would drive the wrong bones.
            if (model == "data/art/models/ni_mustafarian.alo"
                && (path == "data/art/models/ni_mustafarian_fl_die_00.ala"
                    || path == "data/art/models/ni_mustafarian_fw_die_00.ala")) {
                checks.check(mesh.bones.size() == 29 && clip.tracks.size() == 22 && !player,
                    body + " rejects the incompatible skeleton for " + path, std::cerr);
                selectable = false;
                std::cout << "Incompatible stock skeleton for " << body << ' ' << path << '\n';
                continue;
            }
            binding->second = player && player.value().playable_frames() > 0 && player.value().frames_per_second() >= 1.0F
                && std::floor(player.value().frames_per_second()) == player.value().frames_per_second();
            checks.check(binding->second, body + " binds " + path + " to " + model, std::cerr);
            selectable = selectable && binding->second;
        }
        if (selectable) animated.insert(core::to_lower(body));
    }
    for (const auto* body : {"squad_rebel_trooper", "squad_stormtrooper", "squad_plex_soldier", "underworld_merc",
                             "rebel_trooper_crush_death_clone", "stormtrooper_crush_death_clone", "plex_soldier_crush_death_clone"})
        checks.check(animated.contains(body), std::string(body) + " has a playable death", std::cerr);
    std::cout << "Checked " << bodies.size() << " infantry bodies and " << bindings.size() << " model/clip pairs\n";
    for (const auto& key : covered) std::cout << "Checked infantry death group " << key << '\n';
    checks.check(covered.contains("damage_crush") && covered.contains("damage_force_lightning")
        && covered.contains("damage_force_whirlwind") && covered.contains("damage_infection"),
        "stock infantry has distinct special deaths", std::cerr);
    return checks.finish();
}
