// EX-63: a contained object stays where it was taken in. A rider the setup places stays at its carrier's setup position while
// the carrier flies on, and the script view answers that place. A battle-time place is never part of a setup.
#include "../../support/check.hpp"
#include "ai_engine.hpp"
#include "tactical_ai_world.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
constexpr tactical::TypeId ship_type = 12, hero_type = 60, member_type = 61;

math::Fixed units(const std::int64_t value) { return math::Fixed::from_raw(value * math::Fixed::scale); }
math::Fixed fraction(const std::int64_t numerator, const std::int64_t denominator) {
    return math::Fixed::from_raw(numerator * math::Fixed::scale / denominator);
}
math::Vec3 at(const std::int64_t x, const std::int64_t y) { return {units(x), units(y), math::Fixed{}}; }

tactical::MotionTable motion() {
    tactical::MotionTable table;
    table.rules = {units(15), units(300)};
    table.profiles = {{ship_type, fraction(264, 100), fraction(48, 1000), fraction(48, 1000), fraction(84, 100), units(3),
        fraction(24, 100), units(5)}};
    return table;
}

// Carrier 10 holds a setup rider (20) with a company member (21); carrier 30 holds rider 40.
tactical::TacticalSetup setup(const bool held_in_setup) {
    tactical::TacticalSetup result;
    result.seed = 1;
    result.first_free_entity_id = 1000;
    result.players = {{owner, 0, 1, tactical::player_flag_commandable}};
    result.units = {{10, ship_type, owner, at(0, 0), math::identity_quat(), {}},
        {30, ship_type, owner, at(0, 4000), math::identity_quat(), {}}};
    tactical::CarriedObject rider;
    rider.entity_id = 20; rider.type_id = hero_type; rider.named_hero = true;
    tactical::CarriedObject member;
    member.entity_id = 21; member.type_id = member_type;
    rider.members.push_back(member);
    expect(tactical::contain_object(result.units[0], rider, false), "the first carrier takes its rider");
    tactical::CarriedObject other;
    other.entity_id = 40; other.type_id = hero_type; other.named_hero = true;
    expect(tactical::contain_object(result.units[1], other, false), "the second carrier takes its rider");
    if (held_in_setup) result.units[1].contained[0].held_at = at(500, 4000);
    return result;
}

bool same(const math::Vec3& left, const math::Vec3& right) { return left.x == right.x && left.y == right.y && left.z == right.z; }

std::uint32_t domain_of(const std::vector<std::uint8_t>& bytes) {
    std::uint32_t value{};
    for (std::size_t i = 0; i < 4 && i < bytes.size(); ++i) value |= static_cast<std::uint32_t>(bytes[i]) << (8U * i);
    return value;
}

} // namespace

int main() {
    {
        tactical::UnitState carrier;
        carrier.entity_id = 1; carrier.position = at(7, 9);
        tactical::CarriedObject first;
        first.entity_id = 2;
        tactical::CarriedObject second;
        second.entity_id = 3; second.held_at = at(1, 1);
        expect(tactical::contain_object(carrier, first, false) && tactical::contain_object(carrier, second, false),
            "the carrier takes both objects");
        expect(!tactical::holds_battle_position(carrier.contained) || carrier.contained[1].held_at.has_value(),
            "only the object given a place has one before the carrier holds them");
        tactical::hold_contained_here(carrier);
        expect(carrier.contained[0].held_at && same(*carrier.contained[0].held_at, at(7, 9)),
            "EX-63: an object taken in during the battle is held where its carrier stands");
        expect(carrier.contained[1].held_at && same(*carrier.contained[1].held_at, at(1, 1)),
            "EX-63: an object already held keeps its place");
    }

    expect(!tactical::TacticalSession::create(setup(true), {}, {}, motion()).has_value(),
        "EX-63: a setup that gives a carried object a held place is refused");

    auto made = tactical::TacticalSession::create(setup(false), {}, {}, motion());
    expect(made.has_value(), "the held rider fixture starts");
    if (!made) {
        std::cerr << made.error().message << '\n';
        return 1;
    }
    auto session = std::make_unique<tactical::TacticalSession>(std::move(made).value());
    const auto moved = session->submit(tactical::PlayerCommand{{1, owner, 1}, {10}, tactical::MovePayload{at(3000, 0), false, false}});
    expect(moved.has_value(), "the carrier's move submits");
    eawr::platform::ThreadWorkerAdapter executor(1);
    for (int frame = 0; frame < 600; ++frame) expect(session->step(executor).has_value(), "the held rider fixture steps");
    const auto carrier = session->unit_state(10);
    expect(carrier && carrier->position.x.raw() > units(1000).raw(), "the first carrier flew away from its setup position");

    auto host = std::make_shared<foc::detail::Host>();
    host->world = session.get();
    foc::AiType ship; ship.type_id = ship_type; ship.name = "SHIP"; ship.locomotor = true;
    foc::AiType hero; hero.type_id = hero_type; hero.name = "HERO"; hero.named_hero = true;
    foc::AiType crew; crew.type_id = member_type; crew.name = "CREW";
    host->setup.content.types = {ship, hero, crew};
    for (const foc::AiType& entry : host->setup.content.types) host->types.emplace(entry.type_id, &entry);
    host->view = foc::detail::build_view(*session, *session->snapshot());

    const ai::ViewUnit* transport = host->view->find(10);
    const ai::ViewUnit* rider = host->view->find(20);
    const ai::ViewUnit* member = host->view->find(21);
    const ai::ViewUnit* still = host->view->find(40);
    expect(transport != nullptr && rider != nullptr && member != nullptr && still != nullptr, "the carriers and riders are in the view");
    if (transport == nullptr || rider == nullptr || member == nullptr || still == nullptr) return 1;
    expect(same(rider->position, at(0, 0)), "EX-63: a setup rider stays at its carrier's setup position");
    expect(!same(rider->position, transport->position), "EX-63: a rider does not follow its carrier");
    expect(same(member->position, at(0, 0)), "EX-63: a company member stays where its company is held");
    expect(same(still->position, at(0, 4000)), "a rider of a carrier that stays put is where its carrier is");
    expect(rider->carrier == 10 && rider->owner == owner && still->carrier == 30, "a rider keeps its carrier and owner");

    const auto bytes = session->save_checkpoint_state();
    expect(bytes.has_value() && (domain_of(bytes.value()) - 38U) < 8192U,
        "EX-63: setup riders add no domain, so their checkpoints keep their bytes");
    if (bytes) {
        auto forged = bytes.value();
        const auto domain = domain_of(forged) + 8192U;
        for (std::size_t i = 0; i < 4; ++i) forged[i] = static_cast<std::uint8_t>((domain >> (8U * i)) & 255U);
        auto fresh = tactical::TacticalSession::create(setup(false), {}, {}, motion());
        expect(fresh.has_value() && !fresh.value().load_checkpoint_state(forged).has_value(),
            "EX-63: a +8192 domain without a held object is refused");
    }
    return local_checker.failures == 0 ? 0 : 1;
}
