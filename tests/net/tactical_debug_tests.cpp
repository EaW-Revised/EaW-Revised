// DC-4 #8372: the debug command over the tactical lockstep adapter. A peer's debug input is refused where the agreed setup
// has no permission, and applied identically on both peers where it does.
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
    value.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 0, 2, tactical::player_flag_commandable}};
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

} // namespace

int main() {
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
    return checker.finish();
}
