// The battle of a LAN/online room takes the preparation the room kept: from the room's holder into the live options.
#include "lobby_early_prepare.hpp"
#include "setup_start_inputs.hpp"

#include <iostream>
#include <memory>

namespace {
namespace viewer = eawr::presentation::godot_backend;
int failures{};
void expect(const bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
} // namespace

int main() {
    const auto match = viewer::make_fake_lan_match("waiting");
    const auto kept = std::make_shared<viewer::LobbyPreparation>();
    match->keep_battle_preparation(kept);
    const eawr::skirmish::FixtureOptions options;
    auto request = viewer::skirmish_early_request(nullptr, options);
    request.multiplayer = true;
    kept->held.keep(kept->held.begin(), request, viewer::SkirmishEarly{});

    const auto handoff = viewer::take_lobby_preparation(*match, request);
    expect(handoff != nullptr, "Start takes what the room kept for the same choices");

    viewer::live_session::Options live;
    viewer::apply_setup_start(live, options, match, handoff);
    expect(live.lan == match && live.fixture == "skirmish", "a LAN start runs the room's skirmish");
    expect(handoff && live.early_skirmish == handoff, "the LAN battle gets the room's preparation");
    expect(live.early_skirmish && live.early_skirmish->request.multiplayer, "and it is the multiplayer one");
    expect(viewer::take_lobby_preparation(*match, request) == nullptr, "taken once");
    return failures == 0 ? 0 : 1;
}
