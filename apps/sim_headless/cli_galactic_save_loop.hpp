#pragma once

#include "cli_galactic_install.hpp"
#include "cli_galactic_install_report.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <memory>

namespace sim_headless::cli {

// --live-save-loop: save the running campaign every save_every-th tick from save_from on, restore each save and, with
// save_continue, run the loaded game beside the original. False at the first refusal or difference (already reported).
[[nodiscard]] bool run_save_loop(const InstalledCampaignRequest& request, InstalledCampaignReport& report,
    eawr::platform::LiveGameSession& game, const eawr::platform::LiveGameSession::Options& live_options,
    eawr::sim::SeatId human);

} // namespace sim_headless::cli
