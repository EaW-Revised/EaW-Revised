#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/animation/land_presence.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/check.hpp"
#include "../../support/env.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
} // namespace

// WLAN-14..17 on the installed FoC data: stormtroopers beside Vader and rebels beside a fallen AT-AT.
int main() {
    using namespace presentation::animation;
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    testing::Checker checks;
    const auto type = [&](const std::string& name) -> std::optional<PresenceType> {
        const auto object = loaded.catalog.resolve(name, data::Category::game_object);
        checks.check(static_cast<bool>(object), name + " resolves", std::cerr);
        if (!object) return std::nullopt;
        return presence_type(object.value());
    };
    const auto exists = [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); };
    const auto attention = *clip_type_index("ATTENTION"), celebrate = *clip_type_index("CELEBRATE");

    const auto vader = type("Darth_Vader");
    const auto trooper = type("Stormtrooper");
    const auto rebel = type("Rebel_Trooper");
    const auto wreck = type("AT_AT_Walker_Death_Clone_00");
    const auto walker = type("AT_AT_Walker");
    if (!vader || !trooper || !rebel || !wreck || !walker) return 1;
    checks.check(vader->source() && vader->range == 100.0, "Darth_Vader is a presence of range 100", std::cerr);
    checks.check(wreck->source() && wreck->range == 200.0, "the fallen AT-AT is a presence of range 200", std::cerr);
    checks.check(!walker->source(), "a standing AT-AT is no presence", std::cerr);
    checks.check(trooper->reacts() && !vader->reacts(), "stormtroopers react, Vader does not", std::cerr);
    checks.check(presence_clip_type(trooper->animations, "Darth_Vader") == attention
        && presence_clip_type(trooper->animations, "Emperor_Palpatine") == attention, "stormtroopers stand to attention", std::cerr);
    checks.check(!presence_clip_type(trooper->animations, "Darth_Vader_Expansion"), "only the listed Vader type", std::cerr);
    checks.check(!presence_clip_type(trooper->animations, "AT_AT_Walker_Death_Clone_00"), "stormtroopers ignore the wreck", std::cerr);
    checks.check(!presence_clip_type(rebel->animations, "Darth_Vader"), "rebels ignore Vader", std::cerr);
    for (const auto* clone : {"AT_AT_Walker_Death_Clone_00", "AT_AT_Walker_Death_Clone_01", "AT_AT_Walker_Death_Clone_02",
             "AT_AT_Walker_Cable_Attack_Death_Clone"}) {
        checks.check(presence_clip_type(rebel->animations, clone) == celebrate, std::string("rebels celebrate at ") + clone, std::cerr);
        const auto clone_type = type(clone);
        checks.check(clone_type && clone_type->source(), std::string(clone) + " is a presence", std::cerr);
    }
    // The stock models have the clips the groups name.
    checks.check(!model_clip_paths("data/art/models/ei_trooper.alo", attention, exists).empty(), "EI_Trooper ATTENTION", std::cerr);
    checks.check(!model_clip_paths("data/art/models/ri_infantry.alo", celebrate, exists).empty(), "RI_Infantry CELEBRATE", std::cerr);

    // A stormtrooper 90 units from Vader takes the record at Vader's next service; one at 150 does not.
    const std::array<double, 3> at{0, 0, 0};
    PresenceMemory near, far;
    const auto ticks = presence_relaxation_ticks(5.0, 30);
    for (std::uint64_t tick = 1; tick <= 30; ++tick) {
        if (presence_service_due(tick, 11)) {
            if (presence_reaches(at, vader->range, {90, 0, 0})) near.react(11, ticks, false, false);
            if (presence_reaches(at, vader->range, {150, 0, 0})) far.react(11, ticks, false, false);
        }
        near.service(false, false);
        far.service(false, false);
    }
    const auto exists_ally = [](std::uint64_t) -> std::optional<bool> { return true; };
    checks.check(presence_choice(near, exists_ally) == 11 && !presence_choice(far, exists_ally), "Vader reaches 90, not 150", std::cerr);
    return checks.finish();
}
