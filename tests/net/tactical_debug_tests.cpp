// DC-4 #8372: the debug command over the tactical lockstep adapter. A peer's debug input is refused where the agreed setup
// has no permission, and applied identically on both peers where it does. #12483: also each seat's share of the order limit.
#include "../support/check.hpp"
#include "eawr/net/tactical_adapter.hpp"
#include "eawr/sim/replay.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace net = eawr::net;
namespace sim = eawr::sim;
namespace tactical = sim::tactical;

eawr::testing::Checker checker;
void expect(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr, "FAIL: "); }

tactical::TacticalSetup setup(const bool permitted) {
    tactical::TacticalSetup value;
    // Player 3 takes no orders (a neutral side).
    value.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 0, 2, tactical::player_flag_commandable}, {3, 0, 3, 0}};
    value.units = {{10, 1, 1}, {11, 1, 2}};
    value.queue_identities = true;
    value.debug_permitted = permitted;
    return value;
}

std::unique_ptr<net::TacticalSessionAdapter> adapter(const bool permitted, const std::vector<tactical::SeatBinding>& bindings) {
    static const sim::InlineExecutor executor;
    auto session = tactical::TacticalSession::create(setup(permitted));
    if (!session) return nullptr;
    return std::make_unique<net::TacticalSessionAdapter>(std::move(session).value(), executor, bindings);
}

// A console line typed by seat 1 against someone else: it must cross the one-command wire envelope, and every peer must treat
// it the same way. `applied` is how many debug commands the battle then records (0: the agreed setup refuses it, which drops
// the command and never ends the session).
void cross_player(const std::vector<tactical::SeatBinding>& bindings, const std::string& name,
    const std::vector<sim::EntityId>& units, const tactical::CommandPayload& payload, const std::size_t applied) {
    const sim::SeatCommandKey key{0, {1}, 0};
    const auto encoded = net::encode_tactical_input(key, bindings[0], {units, payload, true});
    expect(static_cast<bool>(encoded), name + ": encodes");
    if (!encoded) return;
    const net::SeatInput input{key, encoded.value()};
    auto off = adapter(false, bindings);
    auto on_a = adapter(true, bindings);
    auto on_b = adapter(true, bindings);
    if (!off || !on_a || !on_b) { expect(false, name + ": the adapters create"); return; }
    const auto refused = off->validate(input);
    expect(!refused && refused.error().message.find("debug commands are off") != std::string::npos,
        name + ": refused where the agreed setup has no permission");
    for (auto* peer : {on_a.get(), on_b.get()}) {
        expect(static_cast<bool>(peer->validate(input)), name + ": validates where cheats are on");
        expect(static_cast<bool>(peer->install(std::vector<net::SeatInput>{input})), name + ": installs");
        expect(static_cast<bool>(peer->step()) && static_cast<bool>(peer->step()), name + ": the battle goes on");
    }
    expect(on_a->state_hash() == on_b->state_hash() && on_a->simulation().record() == on_b->simulation().record(),
        name + ": both peers agree");
    expect(on_a->simulation().debug_use().count == applied && on_b->simulation().debug_use().count == applied,
        name + ": the battle records " + std::to_string(applied) + " debug command(s)");
}

// #12483: one player floods a battle of three sides with a limit of 96 orders. Half of it is reserved, 16 orders for each side, so
// the flood gets 64 and the other player still has all of its own 16, whether it orders before, between or after the flood.
void order_limit_is_shared_fairly() {
    static const sim::InlineExecutor executor;
    const auto battle = [] {
        auto session = tactical::TacticalSession::create(setup(false));
        if (session) session.value().set_order_bound(96);
        return session;
    };
    const auto order = [](tactical::TacticalSession& session, const std::uint64_t tick, const tactical::PlayerId player, const std::uint64_t sequence) {
        return session.submit({{tick, player, sequence}, {player == 1 ? 10U : 11U}, tactical::StopPayload{}});
    };
    auto late = battle();
    auto mixed = battle();
    if (!late || !mixed) { expect(false, "the battles create"); return; }
    std::size_t flood = 0;
    for (std::uint64_t sequence = 0; sequence < 40; ++sequence) flood += order(late.value(), 0, 2, sequence) ? 1U : 0U;
    expect(static_cast<bool>(late.value().step(executor)), "the flooded tick runs");
    for (std::uint64_t sequence = 0; sequence < 40; ++sequence) flood += order(late.value(), 1, 2, sequence) ? 1U : 0U;
    expect(flood == 64, "the flooding player gets the free half and its own part");
    const auto refused = order(late.value(), 1, 2, 40);
    expect(!refused && refused.error().code == tactical::diagnostic_codes::resource_limit, "its next order is refused as a limit");
    std::size_t honest = 0;
    for (std::uint64_t sequence = 0; sequence < 20; ++sequence) honest += order(late.value(), 1, 1, sequence) ? 1U : 0U;
    expect(honest == 16, "the other player's first order comes after the flood and its whole part is there");
    expect(static_cast<bool>(late.value().submit_object_turn({1, {10, 1, tactical::AbilityKind::defend, tactical::AbilityAction::activate, 0, {}}})),
        "a full order record does not refuse an object's ability use");
    // The same orders in another arrival order: all taken, as a restore that submits the recorded orders again needs.
    std::size_t taken = 0;
    for (std::uint64_t sequence = 0; sequence < 64; ++sequence) {
        if (sequence < 16) taken += order(mixed.value(), 0, 1, sequence) ? 1U : 0U;
        taken += order(mixed.value(), 0, 2, sequence) ? 1U : 0U;
    }
    expect(taken == 80, "the verdict does not depend on the arrival order");
}

// Past its share a seat's orders are dropped on every peer; the other seat's order and the session go on, and a quit counts.
void adapter_drops_only_the_flooding_seat() {
    const std::vector<tactical::SeatBinding> bindings{{{1}, 1}, {{2}, 2}};
    const auto share = sim::seat_order_share(tactical::max_commands, bindings.size());
    const auto input = [&](const std::uint32_t seat, const std::uint64_t sequence, const tactical::CommandPayload& payload) {
        const sim::SeatCommandKey key{0, {seat}, sequence};
        const bool quits = std::holds_alternative<tactical::QuitPayload>(payload);
        auto bytes = net::encode_tactical_input(key, bindings[seat - 1],
            {quits ? std::vector<sim::EntityId>{} : std::vector<sim::EntityId>{seat == 1 ? 10U : 11U}, payload});
        expect(static_cast<bool>(bytes), "the input encodes");
        return net::SeatInput{key, bytes ? std::move(bytes).value() : std::vector<std::uint8_t>{}};
    };
    const std::vector<net::SeatInput> turn{input(1, 0, tactical::StopPayload{}), input(2, share - 1, tactical::StopPayload{}),
        input(2, share, tactical::StopPayload{}), input(2, share + 1, tactical::StopPayload{})};
    auto first = adapter(false, bindings);
    auto second = adapter(false, bindings);
    auto leaving = adapter(false, bindings);
    if (!first || !second || !leaving) { expect(false, "the adapters create"); return; }
    for (auto* peer : {first.get(), second.get()})
        expect(static_cast<bool>(peer->install(turn)) && static_cast<bool>(peer->step()), "the session goes on");
    expect(first->simulation().executed_commands().size() == 2, "seat 1's order and seat 2's last one inside its share run");
    expect(first->state_hash() == second->state_hash(), "both peers agree");
    expect(static_cast<bool>(leaving->install(std::vector{input(2, share + 5, tactical::QuitPayload{})})) && static_cast<bool>(leaving->step())
        && leaving->simulation().executed_commands().size() == 1, "a quit counts past the share");
}

} // namespace

int main() {
    order_limit_is_shared_fairly();
    adapter_drops_only_the_flooding_seat();
    const std::vector<tactical::SeatBinding> bindings{{{1}, 1}, {{2}, 2}};
    const sim::SeatCommandKey key{0, {1}, 0};
    const net::LocalIntent debug{{10}, tactical::ScriptInvulnerablePayload{true}, true};
    const auto encoded = net::encode_tactical_input(key, bindings[0], debug);
    expect(static_cast<bool>(encoded), "a debug intent encodes to the canonical input envelope");
    if (!encoded) return 1;
    const net::SeatInput input{key, encoded.value()};
    // The envelope is not the same as the same payload without the marker.
    const auto plain = net::encode_tactical_input({0, {1}, 1}, bindings[0], {{10}, tactical::StopPayload{}});
    expect(static_cast<bool>(plain), "an ordinary intent still encodes");
    expect(!net::encode_tactical_input(key, bindings[0], {{10}, tactical::ScriptInvulnerablePayload{true}}),
        "the same engine-only payload without the debug marker is refused at admission");
    expect(!net::encode_tactical_input(key, bindings[0], {{10}, tactical::AttackPayload{11}, true}),
        "a debug intent cannot wrap a payload outside the allow-list");

    auto off = adapter(false, bindings);
    auto on_a = adapter(true, bindings);
    auto on_b = adapter(true, bindings);
    expect(off && on_a && on_b, "the adapters create");
    if (!off || !on_a || !on_b) return 1;

    const auto refused = off->validate(input);
    expect(!refused && refused.error().message.find("debug commands are off") != std::string::npos,
        "a debug input is refused with a named diagnostic where the agreed setup has no permission");
    expect(static_cast<bool>(on_a->validate(input)) && static_cast<bool>(on_b->validate(input)),
        "the same input validates where the agreed setup permits it");

    for (auto* peer : {on_a.get(), on_b.get()}) {
        expect(static_cast<bool>(peer->install(std::vector<net::SeatInput>{input})), "the debug input installs");
        expect(static_cast<bool>(peer->step()), "the tick completes");
        expect(static_cast<bool>(peer->step()), "a second tick completes");
    }
    expect(on_a->state_hash() == on_b->state_hash(), "both peers agree on the state hash after the debug command");
    expect(on_a->simulation().debug_use().count == 1 && on_b->simulation().debug_use().count == 1
        && on_a->simulation().debug_use() == on_b->simulation().debug_use(),
        "both peers mark the battle as using a debug command, identically");
    expect(on_a->simulation().record() == on_b->simulation().record(), "both peers record the same command history");

    // A clean battle on the same setup (no debug input) is not marked.
    auto clean = adapter(true, bindings);
    if (clean) {
        expect(static_cast<bool>(clean->install(std::vector<net::SeatInput>{})) && static_cast<bool>(clean->step()),
            "a clean tick runs");
        expect(clean->simulation().debug_use().count == 0, "a permitted battle that used nothing is not marked");
    }

    // Every console command that can name another player's side, one per kind.
    using Kind = tactical::BattleCheatKind;
    const tactical::BattleCheatPayload movement{Kind::movement, static_cast<std::uint32_t>(tactical::MovementPart::parking), 1};
    cross_player(bindings, "movement", {}, movement, 1);
    const sim::SeatCommandKey guest_key{0, {2}, 0};
    const auto guest = net::encode_tactical_input(guest_key, bindings[1], {{}, movement, true});
    auto host = adapter(true, bindings);
    expect(guest && host && !host->validate({guest_key, guest.value()})
        && !host->install(std::vector<net::SeatInput>{{guest_key, guest.value()}}),
        "movement from the guest is refused at both admission and installation");
    const auto cheat = [](const Kind kind, const std::uint32_t value, const std::int64_t whole_credits = 0) {
        return tactical::BattleCheatPayload{kind, value, static_cast<tactical::TypeId>(whole_credits * sim::math::Fixed::scale)};
    };
    tactical::ScriptCreateObjectPayload create;
    create.type = 1;
    create.owner = 2;
    create.identity = tactical::script_creation_namespace | (std::uint64_t{1} << tactical::script_reference_member_bits);
    cross_player(bindings, "money 5 p2", {}, cheat(Kind::grant_credits, 2, 5), 1);
    cross_player(bindings, "money -5 p2", {}, cheat(Kind::grant_credits, 2, -5), 1);
    cross_player(bindings, "victory p2", {}, cheat(Kind::victory, 2), 1);
    cross_player(bindings, "endbattle p2", {}, cheat(Kind::end_battle, 2), 1);
    cross_player(bindings, "complete p2", {}, cheat(Kind::complete, 2), 1);
    cross_player(bindings, "complete p3", {}, cheat(Kind::complete, 3), 1);
    cross_player(bindings, "reveal p2", {}, tactical::RevealAllPayload{2, false}, 1);
    cross_player(bindings, "spawn for p2", {}, create, 1);
    cross_player(bindings, "kill an enemy unit", {11}, tactical::DamagePayload{sim::math::Fixed::from_raw(sim::math::Fixed::scale)}, 1);
    cross_player(bindings, "kill -silent an enemy unit", {11}, tactical::ScriptDespawnPayload{}, 1);
    // A target the battle does not have, or one that takes no orders: dropped on every peer, the session goes on.
    cross_player(bindings, "reveal p9", {}, tactical::RevealAllPayload{9, false}, 0);
    cross_player(bindings, "money 5 p9", {}, cheat(Kind::grant_credits, 9, 5), 0);
    cross_player(bindings, "money 5 p3", {}, cheat(Kind::grant_credits, 3, 5), 0);
    cross_player(bindings, "victory p3", {}, cheat(Kind::victory, 3), 0);
    expect(!net::encode_tactical_input(key, bindings[0], {{}, tactical::RevealAllPayload{0, false}, true}),
        "a console command naming no player does not encode");
    return checker.finish();
}
