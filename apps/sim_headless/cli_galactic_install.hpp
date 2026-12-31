#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <filesystem>
#include <string>

// sim_headless --galactic <campaign name> --game-root <install> [--mod-root <leaf;parent;...>] [--ticks <n>]
//     [--seed <n>] [--workers <n>] [--census-out <report.json>]
// Starts a stock or mod campaign from the installed data, one stage at a time (mount, catalog, galactic tables,
// plan, services, placement, session, ticks). Each stage prints one line; the first failing stage ends the run
// with its diagnostic. The JSON report carries the stages and the galactic loader's issue families with counts.
namespace sim_headless::cli {

struct InstalledCampaignRequest {
    std::string campaign;
    std::string game_root;
    std::filesystem::path mod_root;
    std::uint64_t ticks{};
    std::uint64_t live_ticks{}; // run the viewer's live session with the native AI for this many ticks (0 = off)
    std::uint64_t live_galactic_frames{}; // with live: stop once the galactic clock reaches this frame, live_ticks being the cap (0 = run live_ticks)
    std::uint64_t live_battle_limit{}; // with live: session ticks one child battle may run before the run fails (0 = any)
    bool live_ai{}; // install the native AI for the live run
    bool lobby_prepare{}; // measure the production two-seat lobby preparation, without starting gameplay
    // #3148: write the auto-resolve profile of every type and what building them costs, then stop. The campaign may be
    // "auto": the one with the most planets.
    std::string auto_resolve_report;
    std::string auto_resolve_pairs; // attacker:target names, comma separated, printed both ways in that report
    std::string perception_trace; // --live-perception: root equation whose failed leaves are printed
    std::uint64_t goals_every{}; // with live_ai: note the native AI's goals every this many ticks (0 = off)
    bool fingerprint{}; // with live: note a SHA-256 of the live run's end state (#6933); off by default
    std::uint64_t play_ticks{}; // each of the human player's test orders may run this long (0 = no orders)
    std::string play_buy; // with play: also buy this structure type and report the human's credits per fiscal cycle before and after
    std::uint64_t seed{42};
    std::size_t workers{1};
    std::string report_path;
    std::string save_loop_directory; // Save and verify every save_every-th tick (default fifth) from save_from on, in this directory.
    std::uint64_t save_every{5}, save_from{5};
    std::uint64_t save_continue{}; // Then run the loaded game this many ticks and compare its tick hashes with the original's.
    std::size_t save_continue_workers{}; // The loaded game's worker count (0: the run's own).
    // With live: answer the human seat's open hero menu by taking its n-th buyable row (0 = the first).
    std::optional<std::size_t> hero_choice{};
};

[[nodiscard]] int run_installed_campaign(const InstalledCampaignRequest& request);

} // namespace sim_headless::cli
