// UA-05, FC-61: when a turret object shows its power-down and power-up clips (presentation::live::BasePowerClips).

#include "../../support/check.hpp"
#include "eawr/presentation/live/base_power_clips.hpp"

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

} // namespace

int main() {
    outage_and_return();
    admission();
    if (checks.failures == 0) std::cout << "base power clip contracts passed\n";
    return checks.failures == 0 ? 0 : 1;
}
