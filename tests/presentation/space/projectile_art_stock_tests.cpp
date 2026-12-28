// BP-01 coverage on the installed game: every projectile type that names land art, and every effect object one of them
// names, must resolve through the viewer's model rule to a model or particle system that has something to draw.
// The game root comes from EAWR_EAW_GAME_ROOT (exit 77 without it). Failures name object types only.
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/live/projectiles.hpp"
#include "eawr/presentation/particles/particles.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/check.hpp"
#include "../../support/env.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;

testing::Checker checks;
void expect(const bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }

template <class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}

[[nodiscard]] std::string trimmed(const std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return std::string(text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1));
}

[[nodiscard]] std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}
} // namespace

int main() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: the installed game is required\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    const auto access = cache.access();

    const auto text = [](const data::EffectiveObject& object, const char* tag) {
        return trimmed(object.single_text(tag));
    };
    // A surface, a particle proxy, or (a particle ALO) at least one emitter.
    const auto draws = [&](const std::string& name) {
        const std::string path = assets::resolve_model(filesystem, name, "projectile art coverage");
        if (path.empty()) return false;
        if (const auto* model = access.model(path)) return !model->meshes.empty() || !model->proxies.empty();
        auto bytes = filesystem.open(path);
        if (!bytes) return false;
        const auto system = presentation::particles::load_alo(bytes.value(), path);
        return system.has_value() && !system.value().emitters.empty();
    };
    std::set<std::string> seen;
    std::size_t projectiles = 0, effects = 0;
    // `invisible`: the art FoC itself ships to draw nothing (melee and ability carriers).
    const auto check = [&](const std::string& id, const data::EffectiveObject& object) {
        const std::string land = text(object, "Land_Model_Name");
        if (land.empty() || lower(land).find("invisible") != std::string::npos) return false;
        const std::string space = text(object, "Space_Model_Name");
        const std::string name(presentation::live::battle_model_name(land, space, true));
        expect(!name.empty() && draws(name), id + " names land art the viewer draws nothing for");
        return true;
    };
    for (const data::Definition& definition : loaded.catalog.definitions()) {
        if (definition.type_name != "Projectile" || !seen.insert(definition.id).second) continue;
        const auto object = loaded.catalog.resolve(definition.id, data::Category::game_object);
        if (!object) continue;
        // BP-01: the laser beam and kite need no model.
        const std::string custom = text(object.value(), "Projectile_Custom_Render");
        if (custom != "1" && custom != "2" && check(definition.id, object.value())) ++projectiles;
        for (const char* tag : {"Projectile_Object_Detonation_Particle", "Projectile_Lifetime_Detonation_Particle",
                 "Projectile_Ground_Detonation_Particle", "Projectile_Object_Armor_Reduced_Detonation_Particle",
                 "Projectile_Absorbed_By_Shields_Particle"}) {
            const std::string effect = text(object.value(), tag);
            if (effect.empty() || !seen.insert("effect " + effect).second) continue;
            const auto particle = loaded.catalog.resolve(effect, data::Category::game_object);
            if (particle && check(effect, particle.value())) ++effects;
        }
    }
    // The stock game has both, so an empty walk is a broken test, not a pass.
    expect(projectiles > 0 && effects > 0, "the catalog has land projectile models and effects");
    std::cout << "land projectile models " << projectiles << ", effect objects " << effects << '\n';
    return checks.finish();
}
