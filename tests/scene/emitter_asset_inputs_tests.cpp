// The inputs of the live units' emitter preparation (apps/viewer/src/emitter_asset_inputs.hpp): the same requests in the
// same order as a walk over every ship, copied, and comparable. The objects are invented here; no installation is read.

#include "../support/check.hpp"
#include "emitter_asset_inputs.hpp"

#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using eawr::presentation::godot_backend::choose_emitters_ahead;
using eawr::presentation::godot_backend::EmitterAssetInputs;
using eawr::scene::HardpointAttachment;
using eawr::scene::Placement;

eawr::testing::Checker local_checker;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

struct Ship final {
    Placement placement;
    std::vector<HardpointAttachment> hardpoints;
    bool death_clone{};
    bool projectile_idle{};
};

Ship ship(const std::string& model, const std::vector<std::string>& effects, const std::vector<std::string>& mounts = {}) {
    Ship result;
    result.placement.model_path = model;
    for (const auto& path : effects) {
        eawr::scene::AttachedEffect effect;
        effect.resolved = path;
        result.placement.effects.push_back(effect);
    }
    for (const auto& path : mounts) {
        HardpointAttachment hardpoint;
        hardpoint.resolved = true;
        hardpoint.model = path;
        result.hardpoints.push_back(hardpoint);
    }
    return result;
}

EmitterAssetInputs inputs_of(const std::vector<Ship>& ships) {
    EmitterAssetInputs inputs;
    for (const Ship& one : ships) inputs.add(one.placement, one.hardpoints, one.death_clone, one.projectile_idle);
    return inputs;
}

// The assets in the order they are first asked for, as the preparation asks: model, its effects, its mounts.
std::vector<std::string> first_requests(const std::vector<Ship>& ships) {
    std::vector<std::string> order;
    std::set<std::string> seen;
    const auto ask = [&](const std::string& path) { if (!path.empty() && seen.insert(path).second) order.push_back(path); };
    for (const Ship& one : ships) {
        ask(one.placement.model_path);
        for (const auto& effect : one.placement.effects) ask(effect.resolved);
        if (one.projectile_idle) ask(one.placement.idle_animation);
        if (one.death_clone) continue;
        for (const auto& hardpoint : one.hardpoints) if (hardpoint.resolved) ask(hardpoint.model);
    }
    return order;
}
std::vector<std::string> first_requests(const EmitterAssetInputs& inputs) {
    std::vector<std::string> order;
    std::set<std::string> seen;
    const auto ask = [&](const std::string& path) { if (!path.empty() && seen.insert(path).second) order.push_back(path); };
    for (const auto& recipe : inputs.recipes()) {
        ask(recipe.model_path);
        for (const auto& effect : recipe.effects) ask(effect);
        ask(recipe.projectile_idle_animation);
        for (const auto& mount : recipe.hardpoint_models) ask(mount);
    }
    return order;
}

void repeats_and_order() {
    const Ship cruiser = ship("cruiser", {"engine", "", "smoke"}, {"turret", "dish"});
    const Ship fighter = ship("fighter", {"glow"});
    Ship wreck = ship("cruiser", {"engine", "", "smoke"}, {"turret", "dish"});
    wreck.death_clone = true;
    Ship shot = ship("shot", {"ring"});
    shot.placement.idle_animation = "spin";
    shot.projectile_idle = true;
    const std::vector<Ship> ships{fighter, cruiser, fighter, wreck, cruiser, shot, shot, fighter, wreck};
    const auto inputs = inputs_of(ships);
    expect(inputs.recipes().size() == 4U, "a repeated ship adds no recipe; its death clone has its own");
    expect(first_requests(inputs) == first_requests(ships), "the requests come in the order of a walk over every ship");
    expect(inputs.recipes()[1].effects == std::vector<std::string>({"engine", "", "smoke"}),
        "an unresolved effect keeps its proxy ordinal");
    expect(inputs.recipes()[2].hardpoint_models.empty(), "a death clone asks for no hardpoint model");
    expect(inputs.recipes()[3].projectile_idle_animation == "spin", "a model projectile asks for its idle clip");
}

void every_difference_counts() {
    const Ship base = ship("cruiser", {"engine"}, {"turret"});
    const auto differs = [&](const Ship& other, const std::string_view message) {
        expect(inputs_of({base, other}).recipes().size() == 2U, message);
        expect(!(inputs_of({base}) == inputs_of({other})), message);
    };
    differs(ship("frigate", {"engine"}, {"turret"}), "another model is another recipe");
    differs(ship("cruiser", {"smoke"}, {"turret"}), "another effect is another recipe");
    differs(ship("cruiser", {"engine", "smoke"}, {"turret"}), "one more effect is another recipe");
    differs(ship("cruiser", {"engine"}, {"dish"}), "another mount is another recipe");
    differs(ship("cruiser", {"engine"}, {"turret", "dish"}), "one more mount is another recipe");
    differs(ship("cruiser", {"engine"}), "one mount less is another recipe");
    Ship spinning = base;
    spinning.placement.idle_animation = "spin";
    expect(inputs_of({base}) == inputs_of({spinning}), "a ship's idle clip is not an emitter asset");
    spinning.projectile_idle = true;
    differs(spinning, "a projectile's idle clip is");
    Ship unresolved = base;
    unresolved.hardpoints.front().resolved = false;
    differs(unresolved, "an unresolved hardpoint attaches nothing");
}

void comparison() {
    const Ship a = ship("a", {"x"}), b = ship("b", {"y"});
    expect(inputs_of({a, b, a}) == inputs_of({a, b}), "a later repeat changes nothing");
    expect(!(inputs_of({a, b}) == inputs_of({b, a})), "the order counts: it is the prewarm's order");
    expect(!(inputs_of({a}) == inputs_of({a, b})), "an appended ship with a new recipe counts");
    std::vector<Ship> ships{a, b};
    const auto before = inputs_of(ships);
    ships.front().placement.effects.clear();
    expect(!(before == inputs_of(ships)), "the inputs are copies: a later change of the population shows");
}

void damage_proxies() {
    Ship pad = ship("pad", {"ambient", "fire", "glow", "", "ash"}, {"mount"});
    pad.placement.effects[0].proxy_name = "ambient";
    pad.placement.effects[1].proxy_name = "fire_ALT7";
    pad.placement.effects[2].proxy_name = "glow_ALT1";
    pad.placement.effects[3].proxy_name = "missing_ALT7";
    pad.placement.effects[4].proxy_name = "ash_ALT7";
    EmitterAssetInputs inputs;
    inputs.add_damage(pad.placement, {2});
    expect(inputs.recipes().empty(), "a stage without matching proxies loads nothing");
    inputs.add_damage(pad.placement, {7});
    inputs.add_damage(pad.placement, {7});
    expect(inputs.partial() && inputs.recipes().size() == 1 && inputs.recipes()[0].hardpoint_models.empty()
        && inputs.recipes()[0].effects == std::vector<std::string>{"", "fire", "", "", "ash"},
        "placed pads share one damage recipe, preserving proxy ordinals and omitting unrelated effects");
    expect(!(inputs == inputs_of({ship("pad", {"", "fire", "", "", "ash"})})),
        "partial damage inputs cannot stand in for a complete inventory that disables on-demand bindings");
    Ship hidden = ship("hidden", {"smoke", "smoke", "smoke", "smoke", "smoke"});
    hidden.placement.effects[0].proxy_name = "smoke_alt7";
    hidden.placement.effects[1].proxy_name = "smoke_LOD0_ALT7";
    hidden.placement.effects[2].proxy_name = "smoke_ALT7_LOD0";
    hidden.placement.effects[3].proxy_name = "smoke_ALT7suffix";
    hidden.placement.effects[4].proxy_name = "smoke_ALT7_ALT7";
    EmitterAssetInputs rejected;
    rejected.add_damage(hidden.placement, {7});
    expect(rejected.recipes().empty(), "land rejects lowercase, LOD and malformed damage selectors before warming");
}

void policy() {
    const std::vector<std::string> none, off{"--eawr-emitters-ahead", "off"}, on{"--eawr-emitters-ahead", "on"};
    expect(choose_emitters_ahead(true, false, none), "a battle prepares its emitters beside its ships");
    expect(!choose_emitters_ahead(false, false, none), "the Safe render thread does not");
    expect(!choose_emitters_ahead(false, false, on), "and `on` never beats it");
    expect(!choose_emitters_ahead(true, true, none), "the menu's demo battle does not");
    expect(!choose_emitters_ahead(true, false, off), "off turns it off");
    expect(choose_emitters_ahead(true, false, on), "on keeps it on");
}

} // namespace

int main() {
    repeats_and_order();
    every_difference_counts();
    comparison();
    damage_proxies();
    policy();
    if (local_checker.failures) return EXIT_FAILURE;
    std::cout << "emitter asset inputs: OK\n";
    return EXIT_SUCCESS;
}
