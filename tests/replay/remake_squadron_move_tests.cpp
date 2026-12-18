// FO-11 on the Remake chain's own data: one move of a Separatist HMP gunship squadron (4 craft, Max_Speed 2.5) and a
// Vulture droid squadron (16 craft, Max_Speed 3.5). The three starts and the expected speeds follow the original game's
// recording of the same orders: neither squadron ever stops, the Vultures ahead of their place slow to about their own
// Min_Speed (30) and the gunships never exceed their Max_Speed (75).
// Needs EAWR_EAW_GAME_ROOT and the Remake chain (EAWR_REMAKE_MOD_CHAIN); skips (77) without them.
#include "../support/check.hpp"
#include "../support/env.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {
namespace t = eawr::sim::tactical;
namespace math = eawr::sim::math;
using math::Fixed;

eawr::testing::Checker checker;
void check(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr); }
Fixed whole(const std::int64_t value) { return Fixed::from_integer(value).value(); }
double as_double(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }

constexpr eawr::sim::EntityId gunships = 10;
constexpr eawr::sim::EntityId vultures = 30;
constexpr std::uint64_t window = 90; // 3 s of 30 logical frames

struct Start {
    const char* name;
    std::array<std::int64_t, 2> gunship;
    std::array<std::int64_t, 2> vulture;
    std::array<std::int64_t, 2> destination;
};

// Speeds in units a second over 3 s windows, from 6 s after the order (both have turned onto the path) until the
// squadron is 500 short of the point.
struct Speeds {
    double slowest{1.0e9};
    double fastest{};
};

struct Content {
    t::MotionTable motion;
    t::DurabilityTable durability;
    std::array<t::TypeId, 2> types{};
};

bool run(const Content& content, const Start& start) {
    t::TacticalSetup setup;
    setup.seed = 10528;
    setup.players = {{1, 1, 1, t::player_flag_commandable}};
    std::map<eawr::sim::EntityId, std::vector<eawr::sim::EntityId>> members;
    for (const auto& [container, type, place] : {std::tuple{gunships, content.types[0], start.gunship},
             std::tuple{vultures, content.types[1], start.vulture}}) {
        const auto* squadron = content.motion.squadrons.find_squadron(type);
        if (squadron == nullptr) { check(false, "the squadron type binds"); return false; }
        const math::Vec3 centre{whole(place[0]), whole(place[1]), {}};
        setup.units.push_back({container, type, 1, centre, math::identity_quat(), {}});
        t::Squadron formed{container, {}};
        for (std::size_t index = 0; index < squadron->members.size(); ++index) {
            const auto id = container + 1 + static_cast<eawr::sim::EntityId>(index);
            const auto& offset = squadron->offsets[index];
            setup.units.push_back({id, squadron->members[index], 1,
                {Fixed::from_raw(centre.x.raw() + offset.x.raw()), Fixed::from_raw(centre.y.raw() + offset.y.raw()), offset.z}, math::identity_quat(), {}});
            formed.members.push_back(id);
            members[container].push_back(id);
        }
        setup.squadrons.push_back(formed);
    }
    auto made = t::TacticalSession::create(setup, {}, content.durability, content.motion);
    check(static_cast<bool>(made), "the pair's session creates");
    if (!made) { std::cerr << made.error().message << '\n'; return false; }
    auto session = std::move(made).value();
    const math::Vec3 destination{whole(start.destination[0]), whole(start.destination[1]), {}};
    const auto centroid = [&](const eawr::sim::EntityId container) {
        std::array<double, 2> sum{};
        double count = 0.0;
        for (const auto id : members.at(container)) {
            if (const auto unit = session.unit_state(id)) {
                sum[0] += as_double(unit->position.x);
                sum[1] += as_double(unit->position.y);
                count += 1.0;
            }
        }
        if (count > 0.0) { sum[0] /= count; sum[1] /= count; }
        return sum;
    };
    eawr::platform::ThreadWorkerAdapter executor(4);
    const auto submitted = session.submit(
        {{session.completed_tick(), 1, 0}, {gunships, vultures}, t::MovePayload{destination}});
    check(static_cast<bool>(submitted), "one move order for both squadrons submits");
    std::map<eawr::sim::EntityId, Speeds> speeds;
    std::map<eawr::sim::EntityId, std::array<double, 2>> previous{{gunships, centroid(gunships)},
        {vultures, centroid(vultures)}};
    std::cout << "run " << start.name << ": second | gunships x y speed | vultures x y speed\n";
    for (std::uint64_t tick = 1; tick <= 60 * 30; ++tick) {
        const auto stepped = session.step(executor);
        check(static_cast<bool>(stepped), "the session steps");
        if (!stepped) { std::cerr << stepped.error().message << '\n'; return false; }
        if (tick % window != 0) continue;
        std::cout << "  " << tick / 30;
        for (const auto container : {gunships, vultures}) {
            const auto at = centroid(container);
            const auto& before = previous.at(container);
            const double speed = std::hypot(at[0] - before[0], at[1] - before[1]) / 3.0;
            const double left = std::hypot(at[0] - static_cast<double>(start.destination[0]),
                at[1] - static_cast<double>(start.destination[1]));
            if (tick > 6 * 30 && left > 500.0) {
                auto& seen = speeds[container];
                seen.slowest = std::min(seen.slowest, speed);
                seen.fastest = std::max(seen.fastest, speed);
            }
            previous[container] = at;
            std::cout << " | " << static_cast<int>(at[0]) << ' ' << static_cast<int>(at[1]) << ' '
                << static_cast<int>(speed);
        }
        std::cout << '\n';
    }
    const auto& gunship = speeds[gunships];
    const auto& vulture = speeds[vultures];
    std::cout << "run " << start.name << ": gunships " << gunship.slowest << " to " << gunship.fastest
        << ", vultures " << vulture.slowest << " to " << vulture.fastest << '\n';
    const std::string run_name = start.name;
    check(gunship.slowest > 20.0, "FO-11 " + run_name + ": the gunships never stop for the Vultures");
    check(vulture.slowest > 20.0, "FO-11 " + run_name + ": the Vultures never stop for the gunships");
    if (run_name == "vultures ahead") {
        check(vulture.slowest < 50.0, "FO-11: Vultures ahead of their place slow to about their own minimum");
    }
    check(gunship.fastest < 85.0, "FO-11 " + run_name + ": the gunships keep to their own maximum");
    return true;
}
} // namespace

int main() {
    const auto game = eawr::testing::game_root();
    const auto mount = eawr::testing::remake_mount();
    if (!game || !mount || !mount->chain) {
        std::cout << "SKIP: set EAWR_EAW_GAME_ROOT and EAWR_REMAKE_MOD_CHAIN (the Remake chain with its submods)\n";
        return 77;
    }
    auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(mount->mod_root));
    for (const auto& [name, root] : roots) {
        if (!std::filesystem::is_directory(root)) {
            std::cout << "SKIP: Remake chain layer is not installed: " << name << '\n';
            return 77;
        }
    }
    roots.emplace_back("expansion", std::filesystem::path(*game) / "corruption" / "Data");
    roots.emplace_back("base", std::filesystem::path(*game) / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) { std::cerr << chain.error().message << '\n'; return 1; }
    std::vector<eawr::vfs::MountSpec> specs;
    for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
    auto filesystem = eawr::vfs::Vfs::mount(specs);
    if (!filesystem) { std::cerr << filesystem.error().message << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::remake);
    if (!catalog) { std::cerr << catalog.error().message << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    input.types = {"HMP_Gunship_Squadron", "Vulture_Droid_Squadron"};
    const auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << tables.error().message << '\n'; return 1; }
    auto motion = eawr::units::motion_table(tables.value());
    auto durability = eawr::units::durability_table(tables.value());
    if (!motion || !durability) {
        std::cerr << (motion ? durability.error().message : motion.error().message) << '\n';
        return 1;
    }
    Content content{std::move(motion).value(), std::move(durability).value(),
        {eawr::assets::object_type_crc("HMP_Gunship_Squadron"),
            eawr::assets::object_type_crc("Vulture_Droid_Squadron")}};
    for (const auto type : content.types) {
        const auto* squadron = content.motion.squadrons.find_squadron(type);
        if (squadron == nullptr) { std::cerr << "squadron type not bound\n"; return 1; }
        const auto* craft = content.motion.squadrons.find_craft(squadron->members.front());
        std::cout << "squadron members " << squadron->members.size() << " craft max " << as_double(craft->max_speed)
            << " min " << as_double(craft->min_speed) << " team min " << as_double(squadron->formation_min_speed)
            << " team deceleration " << as_double(squadron->formation_deceleration) << '\n';
    }
    for (const auto& start : {Start{"abreast", {-2000, -2100}, {-2000, -2900}, {2000, -2500}},
             Start{"vultures behind", {-1500, -2500}, {-2500, -2500}, {1500, -2500}},
             Start{"vultures ahead", {-2500, -2500}, {-1500, -2500}, {1500, -2500}}}) {
        if (!run(content, start)) break;
    }
    return checker.finish();
}
