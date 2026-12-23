#pragma once

#include "live_session_options.hpp"

#include <memory>
#include <utility>

namespace eawr::presentation::godot_backend {

// What a selected skirmish start (the setup screen's, or a LAN/online room's) hands the live battle. Single player and
// multiplayer alike take the early preparation: the load stage itself refuses one made for other choices.
inline void apply_setup_start(live_session::Options& live, const skirmish::FixtureOptions& setup,
    std::shared_ptr<LanMatch> lan, std::shared_ptr<SkirmishHandoff> early) {
    live.fixture = "skirmish";
    live.skirmish = setup;
    live.lan = std::move(lan);
    live.early_skirmish = std::move(early);
}

} // namespace eawr::presentation::godot_backend
