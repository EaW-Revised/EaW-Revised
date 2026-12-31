// UA-05, FC-61: when a turret object shows its power-down and power-up clips (presentation::live::BasePowerClips).

#include "../../support/check.hpp"
#include "eawr/presentation/live/base_power_clips.hpp"
#include "eawr/presentation/live/base_shield_dome.hpp"

#include <iostream>
#include <optional>
#include <vector>

namespace {

namespace live = eawr::presentation::live;
using eawr::sim::EntityId;
using eawr::sim::tactical::TacticalInstance;

eawr::testing::Checker checks;
void expect(const bool condition, const char* what) { checks.check(condition, what, std::cerr); }

constexpr live::BasePowerClip down{31, 30.0};
constexpr live::BasePowerClip up{21, 15.0};
constexpr EntityId tower = 7;

TacticalInstance object(const EntityId id, const bool unpowered, const bool turret = true) {
    TacticalInstance instance;
    instance.entity_id = id;
    instance.unpowered = unpowered;
    if (turret) instance.object_turret = eawr::sim::tactical::WeaponState::TurretState{};
    return instance;
}

bool shows(const std::optional<live::BasePowerPose>& pose, const bool rising, const double frame) {
    return pose && pose->up == rising && pose->frame == frame;
}

void outage_and_return() {
    live::BasePowerClips clips;
    const std::vector on{object(tower, false)}, off{object(tower, true)};
    clips.observe(on, 9);
    expect(!clips.pose(tower, 9.0, down, up), "a tower with power keeps its own pose");
    clips.observe(off, 10);
    expect(shows(clips.pose(tower, 9.5, down, up), false, 0.0), "the clip does not start before the loss");
    expect(shows(clips.pose(tower, 10.0, down, up), false, 0.0), "POWERDOWN starts at its first frame");
    clips.observe(off, 20);
    expect(shows(clips.pose(tower, 20.5, down, up), false, 10.5), "it runs on at its own rate and does not restart");
    clips.observe(off, 500);
    expect(shows(clips.pose(tower, 500.0, down, up), false, 30.0), "and holds its last playable frame through the outage");
    clips.observe(on, 600);
    expect(shows(clips.pose(tower, 600.0, down, up), true, 0.0), "POWERUP starts when the power is back");
    clips.observe(on, 630);
    expect(shows(clips.pose(tower, 630.0, down, up), true, 15.0), "at that clip's own rate");
    expect(shows(clips.pose(tower, 640.0, down, up), true, 20.0), "to its last playable frame");
    expect(!clips.pose(tower, 641.0, down, up), "then the tower has its own pose again");
    clips.observe(off, 700);
    expect(shows(clips.pose(tower, 701.0, down, up), false, 1.0), "a second outage plays POWERDOWN again");
    clips.observe(on, 705);
    expect(shows(clips.pose(tower, 706.0, down, up), true, 0.5), "power back halfway starts POWERUP from its first frame");
}

void admission() {
    live::BasePowerClips clips;
    const std::vector field{object(1, true, false), object(tower, true), object(9, false)};
    clips.observe(field, 3);
    expect(!clips.pose(1, 5.0, down, up), "only an object with a turret requests the clips");
    expect(!clips.pose(9, 5.0, down, up) && !clips.pose(42, 5.0, down, up), "a powered or unknown object shows none");
    expect(shows(clips.pose(tower, 5.0, down, up), false, 2.0), "a tower that never had power switches off from its first tick");
    expect(!clips.pose(tower, 5.0, {}, up), "a model without POWERDOWN keeps its pose");
    clips.observe(std::vector{object(tower, false)}, 6);
    expect(!clips.pose(tower, 7.0, down, {}), "and so does one without POWERUP");
    clips.observe(std::vector{object(9, false)}, 8);
    clips.observe(std::vector{object(tower, false)}, 9);
    expect(!clips.pose(tower, 9.0, down, up), "an object that left the battle leaves nothing for a later one with its ID");
}

// LBS-12: when a land base shield's dome shows, and in which colour.
void base_shield_domes() {
    using Row = eawr::sim::tactical::LandBaseShieldView;
    const Row down{.object = 3, .up = false, .upgraded = true}, up{.object = 5, .up = true}, better{.object = 9, .up = true, .upgraded = true};
    const std::vector rows{down, up, better};
    expect(!live::base_shield_dome({}, 5), "a battle without base shields has no dome");
    expect(!live::base_shield_dome(rows, 3), "a lowered shield has none, whatever its card says");
    expect(live::base_shield_dome(rows, 5) == false, "a raised one shows it in the normal colour");
    expect(live::base_shield_dome(rows, 9) == true, "and in the upgraded colour with the card");
    expect(!live::base_shield_dome(rows, 4) && !live::base_shield_dome(rows, 10), "another object has no dome");
    // Raised, upgraded, dropped and raised again: the dome follows the state of each tick at once.
    std::vector one{down};
    const auto shown = [&](const bool raised, const bool upgraded) {
        one[0].up = raised;
        one[0].upgraded = upgraded;
        return live::base_shield_dome(one, 3);
    };
    expect(shown(true, false) == false && shown(true, true) == true && !shown(false, true) && shown(true, false) == false,
        "the dome comes and goes with the shield");
}

void base_shield_clips() {
    using Row = eawr::sim::tactical::LandBaseShieldView;
    std::vector rows{Row{.object = tower, .up = true}};
    live::BaseShieldClips clips;
    const auto pose = [&](const double tick) { return clips.pose(tower, tick, down, up); };
    clips.observe(rows, 10);
    const auto initial = pose(10);
    expect(initial && initial->up && initial->frame == 0, "a raised shield starts its on clip");
    const auto loop = pose(55);
    expect(loop && loop->frame == 1.5, "a 21-frame, 15 fps shield clip loops after 42 ticks");
    rows.front().up = false;
    clips.observe(rows, 55);
    const auto lowered = pose(56);
    expect(lowered && !lowered->up && lowered->frame == 3, "the off clip starts at the rounded frame and has its own rate");
    rows.front().up = true;
    clips.observe(rows, 59);
    const auto raised = pose(61);
    expect(raised && raised->up && raised->frame == 7, "the on clip resumes from the outgoing off clip");
    rows.front().upgraded = true;
    clips.observe(rows, 62);
    const auto upgraded = pose(62);
    expect(upgraded && upgraded->frame == 0, "an upgrade requests the on clip without an outgoing off frame");
    expect(!clips.pose(tower, 62, down, {}), "no pose for a missing clip");
    clips.observe({}, 63);
    expect(!pose(63), "a removed shield leaves no animation");
}

void base_shield_dome_looks() {
    expect(live::has_base_shield_dome("", "IDLE, REVEAL,base_shield, POWERED", ""), "LBS-01: LandBehavior lists the shield");
    expect(live::has_base_shield_dome("BASE_SHIELD", "", "False"), "and so may Behavior");
    expect(!live::has_base_shield_dome("REVEAL", "BASE_SHIELD_TARGET", ""), "another behaviour is not a shield");
    expect(!live::has_base_shield_dome("", "BASE_SHIELD", "Yes"), "a type that is always off never has a dome");
    const auto normal = live::parse_dome_colour(" 0.25, 0.5, 0.75, 0.5 "), upgraded = live::parse_dome_colour("1.0,0.0, 0.5");
    expect(normal == live::DomeColour{0.25F, 0.5F, 0.75F, 0.5F}, "four authored numbers");
    expect(upgraded == live::DomeColour{1.0F, 0.0F, 0.5F, 1.0F}, "three numbers have alpha 1");
    expect(!live::parse_dome_colour("") && !live::parse_dome_colour("0.5, 0.5") && !live::parse_dome_colour("blue"),
        "a text without three numbers is no colour");
    expect(live::dome_colour(false, normal, upgraded) == normal && live::dome_colour(true, normal, upgraded) == upgraded,
        "each state has its own colour");
    const live::DomeColour blue{0.0F, 0.0F, 1.0F, 1.0F}, magenta{1.0F, 0.0F, 1.0F, 1.0F};
    expect(live::dome_colour(true, normal, {}) == magenta && live::dome_colour(true, {}, {}) == magenta,
        "the mobile generator has no upgraded colour and turns magenta even with a normal colour");
    expect(live::dome_colour(false, {}, upgraded) == blue && live::dome_colour(false, {}, {}) == blue,
        "a missing normal colour is blue regardless of the upgraded colour");
    expect(live::dome_reach({-100.0F, -90.0F}, {100.0F, 90.0F}, 0.75F) == 75.0F,
        "a dome reaches half the wider side of its mesh at the object's scale");
    expect(live::dome_reach({-40.0F, -60.0F}, {60.0F, 60.0F}, 2.0F) == 120.0F, "whichever side that is, and wherever the middle lies");
}

} // namespace

int main() {
    base_shield_domes();
    base_shield_clips();
    base_shield_dome_looks();
    outage_and_return();
    admission();
    if (checks.failures == 0) std::cout << "base power clip contracts passed\n";
    return checks.failures == 0 ? 0 : 1;
}
