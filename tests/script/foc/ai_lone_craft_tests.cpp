// FH-13, WHE-SQ-02: the sim flies a lone flyer as the one member of its own flight group. The AI's world view must not
// take it for a squadron craft, or the ship never enters the free store; a real squadron's craft stays out.
#include "../../support/check.hpp"
#include "ai_engine.hpp"
#include "tactical_ai_world.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <iostream>
#include <memory>
#include <string>

namespace {

namespace ai = eawr::script::foc::ai;
namespace foc = eawr::script::foc;
namespace math = eawr::sim::math;
namespace tactical = eawr::sim::tactical;

eawr::testing::Checker local_checker;

void expect(const bool condition, const std::string& message) {
    local_checker.check(condition, message, std::cerr);
}

constexpr tactical::PlayerId owner = 11;
constexpr tactical::TypeId team_type = 40, member_type = 41, lone_type = 50;

math::Fixed units(const std::int64_t value) { return math::Fixed::from_raw(value * math::Fixed::scale); }

math::Vec3 at(const std::int64_t x, const std::int64_t y) { return {units(x), units(y), math::Fixed{}}; }

} // namespace

int main() {
    tactical::TacticalSetup setup;
    setup.seed = 1;
    setup.players = {{owner, 0, 1, tactical::player_flag_commandable}};
    setup.units = {{10, team_type, owner, at(0, 2000), math::identity_quat(), {}},
        {11, member_type, owner, at(0, 2000), math::identity_quat(), {}},
        {50, lone_type, owner, at(0, 0), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};

    tactical::MotionTable motion;
    for (const auto type : {member_type, lone_type}) {
        tactical::CraftProfile craft;
        craft.type_id = type;
        craft.max_speed = units(3); craft.min_speed = units(2); craft.rate_of_turn = units(6); craft.lift = units(6);
        craft.thrust = units(1); craft.roll_rate = units(3); craft.bank_angle = units(70); craft.strafe_distance = units(500);
        motion.squadrons.craft.push_back(craft);
    }
    motion.squadrons.squadrons = {{team_type, {member_type}, {at(0, 0)}, units(1000), units(200), units(300), units(25)},
        {lone_type, {lone_type}, {at(0, 0)}, units(1000), units(200), units(300), units(25)}};

    auto made = tactical::TacticalSession::create(setup, {}, {}, motion);
    expect(made.has_value(), "the lone flyer fixture starts");
    if (!made) {
        std::cerr << made.error().message << '\n';
        return 1;
    }
    auto session = std::make_unique<tactical::TacticalSession>(std::move(made).value());

    auto host = std::make_shared<foc::detail::Host>();
    host->world = session.get();
    foc::AiType team; team.type_id = team_type; team.name = "TEAM"; team.squadron = true; team.locomotor = true;
    foc::AiType member; member.type_id = member_type; member.name = "MEMBER"; member.craft = true;
    foc::AiType lone; lone.type_id = lone_type; lone.name = "LONE"; lone.locomotor = true;
    host->setup.content.types = {team, member, lone};
    for (const foc::AiType& entry : host->setup.content.types) host->types.emplace(entry.type_id, &entry);
    host->view = foc::detail::build_view(*session, *session->snapshot());
    host->ai_world = std::make_shared<ai::TacticalWorld>(*host);
    const ai::Engine engine(host, ai::AiData{}, std::vector<ai::PlanDef>{});

    const ai::ViewUnit* flyer = host->view->find(50);
    const ai::ViewUnit* craft = host->view->find(11);
    expect(flyer != nullptr && craft != nullptr, "both craft are in the view");
    if (flyer == nullptr || craft == nullptr) return 1;
    expect(!flyer->craft, "a lone flyer is not a squadron craft");
    expect(flyer->can_move, "a lone flyer can move");
    expect(engine.unit_service(*flyer, owner), "a lone flyer enters the free store");
    expect(craft->craft && craft->squadron == 10, "a squadron's craft names its team");
    expect(!engine.unit_service(*craft, owner), "a squadron's craft stays out of the free store");
    return local_checker.failures == 0 ? 0 : 1;
}
