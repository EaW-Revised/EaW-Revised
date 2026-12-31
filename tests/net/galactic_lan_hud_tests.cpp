#include "galactic_lan_disconnect.hpp"
#include "galactic_lan_door.hpp"
#include "seat_offer_words.hpp"
#include "galactic_lan_hud.hpp"
#include "galactic_lan_roster.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/net/galactic_clock_policy.hpp"
#include "eawr/net/galactic_recovery.hpp"
#include "eawr/presentation/ui/match_chat_window.hpp"
#include "fake_transport.hpp"
#include "lan_match.hpp"
#include "eawr/campaign/synthetic.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <new>
#include <optional>
#include <iostream>
#include <map>
#include <string_view>
#include <stdexcept>

// Count heap work independently of the notice and meter implementation.
// GCC 14 flags free() in a replaced global operator delete as mismatched with the library's operator new (false positive:
// both global operators are replaced here and pair malloc/free).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
namespace { std::atomic<std::size_t> allocations{0}; }
void* operator new(const std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
void expect(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> T require(eawr::core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().message);
    return std::move(value).value();
}
void waiting_threshold() {
    namespace lan = eawr::presentation::godot_backend;
    eawr::campaign::SyntheticCampaign campaign;
    campaign.name = "galactic-lan-notice-clock";
    const auto setup = require(eawr::campaign::build_synthetic_campaign(campaign));
    eawr::testing::FakeNetwork network(2);
    std::array<eawr::testing::FakeTransport, 2> transports{
        eawr::testing::FakeTransport(network, 0), eawr::testing::FakeTransport(network, 1)};
    eawr::sim::InlineExecutor executor;
    std::array<std::unique_ptr<eawr::campaign::GameSession>, 2> games;
    std::array<std::unique_ptr<lan::GalacticLanMatch>, 2> matches;
    std::array<std::shared_ptr<eawr::platform::LiveGameStepDriver>, 2> drivers;
    lan::GalacticLanOptions options;
    options.seats = {{{1}, true}, {{2}, true}};
    options.exchange_every = 100;
    options.final_tick_count = 500;
    for (std::size_t peer = 0; peer < 2; ++peer) {
        games[peer] = std::make_unique<eawr::campaign::GameSession>(require(eawr::campaign::GameSession::create(setup)));
        matches[peer] = std::make_unique<lan::GalacticLanMatch>(transports[peer], options);
        drivers[peer] = matches[peer]->driver();
    }
    const auto pump = [&](std::size_t peer, std::uint64_t now) {
        network.round = now;
        eawr::platform::LiveGameStepContext context{*games[peer], executor, true, {},
            [](eawr::core::Diagnostic error) { throw std::runtime_error(error.message); }};
        return require(drivers[peer]->step(context, {}, now)).has_value();
    };
    std::uint64_t now = 0;
    for (; now < 100 && (games[0]->completed_tick() < 12 || games[1]->completed_tick() < 12); ++now) {
        pump(0, now); pump(1, now);
    }
    expect(games[0]->completed_tick() >= 12 && games[1]->completed_tick() >= 12, "both drivers start");
    std::uint64_t since = now;
    for (int drain = 0; drain < 32; ++drain, ++now)
        if (pump(0, now)) since = now + 1;
    const auto held = games[0]->completed_tick();
    pump(0, since + 2999);
    expect(matches[0]->view().phase == lan::GalacticLanPhase::running, "no waiting notice before 3 seconds");
    pump(0, since + 3000);
    expect(matches[0]->view().phase == lan::GalacticLanPhase::running, "exactly 3 seconds is still below the notice threshold");
    pump(0, since + 3001);
    expect(matches[0]->view().phase == lan::GalacticLanPhase::waiting_for_peer, "stall beyond 3 seconds shows notice");
    expect(games[0]->completed_tick() == held, "notice does not drive a tick");
    expect(matches[0]->view().waiting_for == std::vector<eawr::net::PeerIndex>{1}, "remote stalled seat identified");
    for (now = since + 3002; now < since + 3200 && games[0]->completed_tick() == held; ++now) {
        pump(1, now); pump(0, now);
    }
    expect(games[0]->completed_tick() > held && matches[0]->view().phase == lan::GalacticLanPhase::running,
        "progress clears waiting without a UI timer");
    for (auto& driver : drivers) driver->session_ended();
}
void clock_policy() {
    using namespace eawr::net;
    GalacticClockLimiter clock(GalacticClockPolicy::limited);
    // #5355 owner decision: 2 speed changes per 10 session seconds per seat (retail's local throttle is 2 per 45 s).
    expect(ClockThrottle::speed_changes_per_window == 2 && ClockThrottle::window_ticks == 300, "one named policy constant");
    expect(clock.admit_speed({2}, 10), "first speed change admitted");
    expect(clock.admit_speed({2}, 11), "the second speed change (2x and back) admitted");
    expect(!clock.admit_speed({2}, 11), "third same-window speed change refused");
    expect(clock.speed_wait_seconds({2}, 11) == 10, "the refusal names the wait until the oldest slot expires");
    expect(clock.admit_speed({7}, 11), "budget is per seat");
    expect(!clock.admit_speed({2}, 309), "10 session seconds have not elapsed");
    expect(clock.speed_wait_seconds({2}, 309) == 1, "a partial second rounds up");
    expect(clock.admit_speed({2}, 310), "oldest slot expires exactly at 10 session seconds");
    expect(!clock.admit_speed({2}, 310), "rolling window retains the other slot");
    // Owner online test 2026-11-17: the change back to 1x is never refused and spends nothing, so the seat that asked
    // for fast forward can always end it.
    expect(clock.admit_speed({2}, 310, true) && clock.admit_speed({2}, 310, true), "a full budget still admits 1x");
    expect(!clock.admit_speed({2}, 310) && clock.speed_wait_seconds({2}, 310) == 1, "the 1x changes spent no budget");
    // Pause and resume never spend the speed budget; only a debounce against double clicks applies.
    GalacticClockLimiter toggles(GalacticClockPolicy::limited);
    for (std::uint64_t tick = 0; tick < 100 * 40; tick += 40) {
        expect(toggles.admit_pause({2}, tick), "spaced pauses are never refused");
        toggles.note_resume({2}, tick + 5);
    }
    expect(toggles.history().empty(), "pause and resume leave no speed history");
    expect(toggles.admit_pause({2}, 5000), "pause admitted");
    expect(!toggles.admit_pause({2}, 5000 + ClockThrottle::pause_debounce_ticks - 1), "a double click is debounced");
    expect(toggles.admit_pause({2}, 5000 + ClockThrottle::pause_debounce_ticks), "the debounce lasts one session second");
    toggles.note_resume({2}, 6000);
    expect(!toggles.admit_pause({2}, 6010), "a pause right after a resume is debounced too");
    clock.expire(3000);
    expect(clock.history().empty() && clock.toggles().empty(), "expired state is bounded and canonical");
    GalacticClockLimiter unrestricted;
    for (int i = 0; i < 100; ++i)
        expect(unrestricted.admit_speed({2}, 0) && unrestricted.admit_pause({2}, 0), "named policy is reversible");
    expect(unrestricted.history().empty() && unrestricted.toggles().empty(), "unrestricted policy has no hidden history");
}
void departure_notice_expires() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    // #11148: the survivors' departure notice is an event message and expires (5 s like the other timed notices; retail has no such notice), the standing state does not.
    const std::vector<hud::LanPlayer> players{
        {0, {1}, "Leia", "Rebel", "remaining players control the faction"},
        {1, {2}, "Piett", "Empire", "remaining players control the faction"},
        {2, {3}, "Bauba", "Hutt", "remaining players control the faction"}};
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    view.departed = {{3}}; view.departed_lost = {{3}};
    hud::LanNoticeModel model;
    const auto first = model.notice(view, players, 1000);
    expect(first.find("Bauba lost connection") != std::string::npos && first.find("can rejoin") != std::string::npos, "the departure is announced");
    expect(model.notice(view, players, 5999).find("lost connection") != std::string::npos, "it stays under 5 s");
    expect(model.notice(view, players, 6000).empty(), "it expires after 5 s while the seat stays departed");
    expect(model.notice(view, players, 900000).empty(), "and does not come back");
    view.departed.clear(); view.departed_lost.clear();
    expect(model.notice(view, players, 900100).empty(), "nothing once the seat is back");
    view.departed = {{3}}; view.departed_lost = {{3}};
    expect(model.notice(view, players, 900200).find("lost connection") != std::string::npos, "a new departure gets its own lifetime");
}
void transient_clock_notices() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    const std::vector<hud::LanPlayer> players{
        {0, {2}, "Leia", "Rebel", "AI takes over Rebel"},
        {1, {7}, "Piett", "Empire", "AI takes over Empire"}};
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    view.clock_actor = {2}; view.clock_action = "paused"; view.clock_change_tick = 10; view.clock_paused = true;
    hud::LanNoticeModel model;
    expect(model.notice(view, players, 100) == "Paused by Leia", "pause receipt appears when presented");
    expect(model.notice(view, players, 5099) == "Paused by Leia", "pause receipt lasts under five presentation seconds");
    expect(model.notice(view, players, 600100) == "Paused by Leia", "pause actor remains visible after ten presentation minutes");
    expect(model.notice(view, players, 600200) == "Paused by Leia", "paused actor stays until an agreed resume");
    view.clock_action = "resumed"; view.clock_change_tick = 11; view.clock_paused = false;
    const auto resumed = model.notice(view, players, 600300);
    expect(resumed == "Leia resumed" && resumed.find("paused") == std::string::npos, "agreed resume immediately replaces the paused line");
    expect(model.notice(view, players, 605300).empty(), "resume receipt also expires");
    view.clock_action = "paused"; view.clock_change_tick = 12; view.clock_paused = true;
    expect(model.notice(view, players, 606000) == "Paused by Leia", "a new pause gets its own lifetime");
    view.clock_paused = false;
    expect(model.notice(view, players, 606100).empty(), "agreed unpaused state clears stale pause text even without a new action event");
    view.clock_paused = true;
    expect(model.notice(view, players, 606200).empty(), "a later hold cannot resurrect a superseded paused receipt");
    view.clock_paused = false;
    view.clock_action.clear(); view.clock_refusals = {{{7}, 20, lan::GalacticLanClockRequest::speed}};
    expect(model.notice(view, players, 607000).find("Piett speed change refused") != std::string::npos, "refusal names its seat");
    expect(!model.notice(view, players, 611999).empty(), "refusal remains visible under five presentation seconds");
    expect(model.notice(view, players, 612000).empty(), "refusal expires with a stopped lockstep frontier");
    expect(model.notice(view, players, 18000).empty(), "retained refusal receipt does not reappear after expiry");
    view.clock_refusals.front().completed_tick = 21;
    expect(!model.notice(view, players, 18001).empty(), "a new refusal gets a new lifetime");
    // #7992: a debounced pause is named as a pause, not as a speed change, and beside a speed refusal of the same seat.
    view.clock_refusals.push_back({{7}, 21, lan::GalacticLanClockRequest::pause});
    expect(model.notice(view, players, 18001) == "Piett speed change refused: 2 per 10 session seconds\n"
        "Piett pause refused: repeated too quickly", "each refused request has its own line");
    view.clock_change_tick = 22; view.clock_action = lan::speed_action_text(false, std::int64_t{2} << 24);
    const auto speed = model.notice(view, players, 18002);
    expect(speed == "Leia set the galactic speed to 2x", "a newer agreed action supersedes older refusal lines");
    view.phase = lan::GalacticLanPhase::waiting_for_peer; view.waiting_for = {1};
    expect(model.notice(view, players, 23002) == "Waiting for Piett", "clock expiry never expires the active waiting notice");
    view.phase = lan::GalacticLanPhase::departed; view.waiting_for.clear(); view.departed = {{7}};
    expect(model.notice(view, players, 50000).find("Piett left") != std::string::npos, "departure remains factual after transient clock messages expire");
}
// #7992: a refusal of the local seat releases only the request it answers.
void refusal_releases_its_own_request() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    using Request = lan::GalacticLanClockRequest;
    constexpr std::int64_t one = std::int64_t{1} << 24, two = 2 * one;
    const eawr::sim::SeatId local{2}, other{7};
    hud::PauseToggleGuard pause;
    hud::SpeedToggleGuard speed;
    hud::LanClockRefusalRelease refusals;
    lan::GalacticLanView view;
    expect(pause.begin(false, true, 10) && speed.begin(one, two, 10), "a pause and a speed change are in flight");
    view.clock_refusals = {{other, 11, Request::pause}, {other, 11, Request::speed}};
    refusals.release(view, local, pause, speed);
    expect(pause.target() && speed.target(), "another seat's refusals release nothing here");
    view.clock_refusals.push_back({local, 12, Request::pause});
    refusals.release(view, local, pause, speed);
    expect(!pause.target() && speed.target() == two, "a refused pause leaves the speed change in flight");
    expect(pause.begin(false, true, 13), "the seat pauses again");
    refusals.release(view, local, pause, speed);
    expect(pause.target() == true, "a refusal already seen does not release a later press");
    view.clock_refusals.push_back({local, 12, Request::speed}); // refused in the same tick as the pause
    refusals.release(view, local, pause, speed);
    expect(!speed.target() && pause.target() == true, "a refused speed change leaves the pause in flight");
}
void notices() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    const std::vector<hud::LanPlayer> players{
        {0, {2}, "Leia", "Rebel", "AI takes over Rebel"},
        {1, {7}, "Piett", "Empire", "AI takes over Empire"}};
    lan::GalacticLanView view;
    expect(hud::lan_notice(view, players).find("Connecting") != std::string::npos, "connecting notice");
    view.phase = lan::GalacticLanPhase::running;
    expect(hud::lan_notice(view, players).empty(), "no notice before the driver's stall threshold");
    view.phase = lan::GalacticLanPhase::waiting_for_peer;
    view.waiting_for = {1};
    expect(hud::lan_notice(view, players) == "Waiting for Piett", "peer index resolves through lobby roster");
    expect(lan::galactic_lan_gameplay_enabled(view), "waiting notice does not block gameplay");
    view.phase = lan::GalacticLanPhase::running;
    view.waiting_for.clear();
    expect(hud::lan_notice(view, players).empty(), "progress clears waiting immediately");
    view.phase = lan::GalacticLanPhase::departed;
    view.departed = {{7}};
    const auto departed = hud::lan_notice(view, players);
    expect(departed.find("Piett left; AI takes over Empire") != std::string::npos, "departure names faction fallback");
    expect(departed.find("separate campaigns") == std::string::npos, "the host of two keeps the one campaign: no split is claimed");
    {
        auto alone = view; alone.departed = {{2}}; alone.departed_lost = {{2}}; alone.split = true;
        const auto text = hud::lan_notice(alone, players);
        expect(text.find("Leia lost connection") != std::string::npos && text.find("separate campaigns") != std::string::npos
            && text.find("can rejoin") == std::string::npos, "a guest that continues alone reads that the campaigns are separate");
    }
    expect(departed.find("Rejoin is disabled") == std::string::npos, "the stale rejoin-disabled text is gone");
    expect(departed.find("can rejoin") == std::string::npos, "a departure of unknown cause promises no return");
    // #8889: a deliberate leave and a lost connection read differently, and both name who takes the seat over.
    {
        auto quit = view; quit.departed_quit = {{7}};
        const auto text = hud::lan_notice(quit, players);
        expect(text.find("Piett left the game; AI takes over Empire") != std::string::npos, "a deliberate leave says the player left the game");
        expect(text.find("lost connection") == std::string::npos && text.find("can rejoin") == std::string::npos, "and does not claim a lost connection");
        auto lost = view; lost.departed_lost = {{7}};
        const auto lost_text = hud::lan_notice(lost, players);
        expect(lost_text.find("Piett lost connection; AI takes over Empire") != std::string::npos, "a lost link says the connection was lost");
        expect(lost_text.find("left the game") == std::string::npos, "and does not claim a deliberate leave");
        expect(lost_text.find("can rejoin") != std::string::npos, "the host of two reads that the lost guest can rejoin");
        // The host seat (peer 0, seat 2 here) is told the same way, with its own takeover text.
        auto host = view; host.departed = {{2}}; host.departed_quit = {{2}};
        expect(hud::lan_notice(host, players).find("Leia left the game; AI takes over Rebel") != std::string::npos,
            "the host's deliberate leave is announced like any seat's, with the host seat's takeover");
    }
    auto coop = players;
    coop[1].departure_control = "Leia retains control of Rebel";
    expect(hud::lan_notice(view, coop).find("AI takes over") == std::string::npos, "co-op departure must not claim AI takeover");
    view.clock_actor = {2};
    view.clock_action = "paused";
    view.clock_paused = true;
    hud::LanNoticeModel clock_notice;
    expect(clock_notice.notice(view, players, 0).find("Paused by Leia") != std::string::npos, "agreed pause actor is named");
    // #6013: a pause taken by a seat that has since left is resumed by the lowest remaining human seat, and only by it.
    expect(hud::lan_releases_departed_pause(view, players, {2}) == false, "the actor still here keeps its pause");
    {
        auto left = view; left.clock_actor = {7};
        expect(hud::lan_releases_departed_pause(left, players, {2}), "the leaver's pause is resumed by the remaining seat");
        expect(!hud::lan_releases_departed_pause(left, players, {7}), "the leaver itself does not resume");
        auto three = players; three.push_back({2, {9}, "Thrawn", "Empire", ""});
        expect(hud::lan_releases_departed_pause(left, three, {2}) && !hud::lan_releases_departed_pause(left, three, {9}),
            "only the lowest remaining seat resumes, so one Resume is sent");
        left.clock_paused = false;
        expect(!hud::lan_releases_departed_pause(left, players, {2}), "nothing to resume when the clock runs");
        left.clock_paused = true; left.phase = lan::GalacticLanPhase::ended;
        expect(!hud::lan_releases_departed_pause(left, players, {2}), "an ended match sends nothing");
    }
    {
        // #6040: a refused recovery shows its reason; the standing start-of-match value is not announced.
        lan::GalacticLanView refused;
        refused.phase = lan::GalacticLanPhase::running;
        refused.recovery_refusal = "checkpoint_unavailable";
        hud::LanNoticeModel model;
        expect(model.notice(refused, players, 1000).empty(), "the standing start-of-match refusal is not an event");
        refused.recovery_refusal = "log_too_old";
        const auto shown = model.notice(refused, players, 2000);
        expect(shown == "Recovery refused: too much play has passed since the checkpoint.", "a new refusal names its reason");
        expect(!model.notice(refused, players, 11999).empty(), "the refusal stays for ten presentation seconds");
        expect(model.notice(refused, players, 12000).empty(), "the refusal expires");
        refused.recovery_refusal = "future_code";
        expect(model.notice(refused, players, 13000) == "Recovery refused (future_code).", "an unknown code is still shown");
        // #6174: every refusal has a sentence. Values past the last one read as malformed_catchup, so a new value is walked too.
        for (unsigned value = 1; value < 256; ++value) {
            const std::string code(eawr::net::galactic_recovery_reason(static_cast<eawr::net::GalacticRecoveryRefusal>(value)));
            const auto line = hud::lan_recovery_refusal_line(code);
            expect(line.find("(" + code + ")") == std::string::npos, ("a refusal code without a sentence: " + code).c_str());
            expect(line.starts_with(code == "divergent_epoch" ? "No recovery possible: " : "Recovery refused: "),
                ("a split match says that no recovery is possible, not that one was refused: " + line).c_str());
        }
        refused.phase = lan::GalacticLanPhase::ended; refused.reason = lan::GalacticLanReason::local_left;
        expect(hud::lan_notice(refused, players) == "You left the Galactic match.", "a plain quit does not repeat a standing refusal");
        // The real quit shape (galactic_lan_match.cpp): a departure message, a standing refusal, recovery not the cause.
        refused.message = "You left the Galactic match at agreed tick 812.";
        expect(hud::lan_notice(refused, players).find("Recovery refused") == std::string::npos,
            "a real quit with its departure message does not show a standing refusal");
        // The quarantine path sets the flag and its own message: the reason follows it.
        refused.message = "Recovery could not publish this peer; the surviving campaign continues.";
        refused.recovery_ended = true;
        expect(hud::lan_notice(refused, players).find("Recovery refused (future_code).") != std::string::npos,
            "an ended match keeps the refusal reason");
        refused.recovery_refusal.clear();
        expect(hud::lan_notice(refused, players) == "You left the Galactic match.\n" + refused.message, "no refusal, no extra line");
    }
    view.phase = lan::GalacticLanPhase::ended;
    view.reason = lan::GalacticLanReason::desync;
    view.message = "hash disagreement at tick 30";
    expect(hud::lan_notice(view, players).find("states diverged") != std::string::npos, "desync reason");
    expect(hud::lan_notice(view, players).find(view.message) != std::string::npos, "driver reason retained");
    view.reason = lan::GalacticLanReason::link_lost;
    expect(hud::lan_notice(view, players).find("connection lost") != std::string::npos, "link loss reason");
}
}
// #5355: the shared speed's words, and the line that says what really runs when the slowest seat holds the match back.
void shared_speed() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    constexpr std::int64_t one = std::int64_t{1} << 24;
    expect(lan::speed_factor_text(2 * one) == "2x" && lan::speed_factor_text(one) == "1x" && lan::speed_factor_text(one / 2) == "0.5x"
        && lan::speed_factor_text(one + one / 4) == "1.25x" && lan::speed_factor_text(4 * one) == "4x", "factor text");
    expect(lan::speed_action_text(false, 2 * one) == "set the galactic speed to 2x"
        && lan::speed_action_text(true, one / 2) == "set the battle speed to 0.5x", "speed action names its clock");
    expect(hud::lan_speed_tooltip().find("2 speed changes per 10 session seconds") != std::string::npos
        && hud::lan_speed_tooltip().find("2x is a request") != std::string::npos, "tooltip states the budget and the request");
    expect(hud::lan_speed_line(one, 30.0).empty() && hud::lan_speed_line(one, std::nullopt).empty(), "no line at 1x");
    expect(hud::lan_speed_line(2 * one, std::nullopt) == "Galactic speed 2x requested; measuring the real pace", "before a measurement");
    expect(hud::lan_speed_line(2 * one, 59.0) == "Galactic speed 2x", "a held 2x reads plainly");
    expect(hud::lan_speed_line(2 * one, 42.0) == "Galactic speed 2x requested, running at 1.4x: the slowest player's computer sets the pace",
        "a slower real pace is named");
    expect(hud::lan_speed_line(2 * one, 1.0).find("running at under 0.1x") != std::string::npos, "a near stop is not shown as 0x");
    expect(hud::lan_speed_line(one / 2, 15.0) == "Galactic speed 0.5x", "slow speeds read plainly too");
    hud::LanPaceMeter meter;
    meter.sample(100, 1000, 2 * one, true);
    expect(!meter.ticks_per_second(), "one sample measures nothing");
    meter.sample(115, 1500, 2 * one, true);
    expect(!meter.ticks_per_second(), "under a second measures nothing");
    for (std::uint64_t ms = 1600, tick = 118; ms <= 4000; ms += 100, tick += 3) meter.sample(tick, ms, 2 * one, true);
    const auto rate = meter.ticks_per_second();
    expect(rate && *rate > 29.0 && *rate < 31.0, "30 ticks a second over the window");
    meter.sample(190, 4100, 2 * one, false);
    expect(!meter.ticks_per_second(), "a pause or battle drops the samples");
    meter.sample(190, 4200, 2 * one, true); meter.sample(250, 5300, one, true);
    expect(!meter.ticks_per_second(), "a new requested speed starts a new measurement");
    meter.sample(260, 5400, one, true); meter.sample(400, 7000, one, true);
    expect(!meter.ticks_per_second(), "a gap in the samples starts a new measurement");
}
// #6276: a high-refresh galaxy HUD has bounded storage and no sampling allocation, including construction.
void fixed_pace_storage() {
    namespace hud = eawr::viewer::galactic;
    constexpr std::int64_t one = std::int64_t{1} << 24;
    const auto before = allocations.load();
    hud::LanPaceMeter busy;
    for (std::uint64_t ms = 10000; ms < 70000; ++ms) busy.sample((ms - 10000) * 30 / 1000, ms, 2 * one, true);
    const auto after = allocations.load();
    expect(after == before, "constructing and sampling the fixed ring allocate nothing");
    expect(busy.samples() <= hud::LanPaceMeter::capacity
        && busy.samples() >= hud::LanPaceMeter::window_ms / hud::LanPaceMeter::sample_ms,
        "a refresh every millisecond keeps only the window's bounded sample set");
    const auto rate = busy.ticks_per_second();
    expect(rate && *rate > 29.0 && *rate < 31.0, "the ring still measures 30 ticks per second");
    hud::LanPaceMeter meter;
    meter.sample(0, 0, one, true);
    for (std::uint64_t ms = 1; ms < 100; ++ms) meter.sample(ms, ms, one, true);
    expect(meter.samples() == 1, "sub-100-ms refreshes take no sample");
    meter.sample(100, 100, one, true);
    expect(meter.samples() == 2, "exactly 100 ms admits a sample");
    meter.sample(101, 101, one + 1, true);
    expect(meter.samples() == 1, "even a one-bit Q24 speed change resets inside the sampling interval");
    meter.sample(102, 102, one + 1, false);
    expect(meter.samples() == 0 && !meter.ticks_per_second(), "pause clears samples before the interval elapses");
    meter.sample(200, 200, one, true); meter.sample(300, 1200, one, true);
    expect(meter.samples() == 2, "exactly the maximum gap keeps the measurement");
    meter.sample(400, 2201, one, true);
    expect(meter.samples() == 1 && !meter.ticks_per_second(), "a longer gap resets");
    meter.sample(401, 2200, one, true);
    expect(meter.samples() == 1, "a presentation clock rollback resets");
    meter.sample(399, 2201, one, true);
    expect(meter.samples() == 1, "a tick rollback resets inside the sampling interval");
}

// #6276: the callback returns borrowed cached text, so long names allocate and the owner is read only on change.
void cached_pause_notice() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    const std::string name(512, 'L');
    const std::vector<hud::LanPlayer> players{{0, {2}, name, "Rebel", ""}, {1, {7}, "Piett", "Empire", ""}};
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    view.clock_paused = true; view.clock_actor = {2};
    unsigned reads = 0;
    const auto read = [&] { ++reads; return view; };
    hud::BattlePauseNotice notice;
    expect(notice.refresh(0, read, players) == "Paused by " + name, "the initial paused state appears even at revision zero");
    const auto before = allocations.load();
    bool same = true;
    for (int refresh = 0; refresh < 10000; ++refresh) same = same && notice.refresh(0, read, players).size() == name.size() + 10;
    const auto after = allocations.load();
    expect(same && reads == 1 && after == before, "unchanged paused refreshes neither read nor allocate and never expire");
    view.clock_actor = {7};
    expect(notice.refresh(1, read, players) == "Paused by Piett" && reads == 2, "an actor change reads and formats once");
    view.clock_paused = false;
    expect(notice.refresh(2, read, players).empty() && reads == 3, "an agreed resume or released system hold clears the line");
    const auto resumed = allocations.load();
    for (int refresh = 0; refresh < 10000; ++refresh) same = same && notice.refresh(2, read, players).empty();
    const auto quiet = allocations.load();
    expect(same && reads == 3 && resumed == quiet, "unchanged resumed refreshes neither read nor allocate");
    view.clock_paused = true; view.clock_actor = {9};
    expect(notice.refresh(3, read, players) == "Paused by Player 9", "an unknown actor uses the existing seat fallback");
    view.phase = lan::GalacticLanPhase::ended;
    expect(notice.refresh(4, read, players).empty(), "a match end clears the paused notice even without a clock action");
    view.phase = lan::GalacticLanPhase::connecting;
    expect(notice.refresh(5, read, players).empty(), "a connecting match hides the pause");
    view.phase = lan::GalacticLanPhase::waiting_for_peer;
    expect(notice.refresh(6, read, players) == "Paused by Player 9", "waiting still permits the shared pause notice");
    view.phase = lan::GalacticLanPhase::departed;
    expect(notice.refresh(7, read, players) == "Paused by Player 9", "a surviving campaign still shows its pause");
}

// #5355 (TP-MP06, review of #6272): a GC battle child's speed notice reads the match view (owner lock and copy) only for
// a clock event it has not taken, and never for events from before the battle.
void battle_speed_notice() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    const std::vector<hud::LanPlayer> players{{0, {2}, std::string(512, 'L'), "Rebel", ""}, {1, {7}, "Piett", "Empire", ""}};
    lan::GalacticLanView view;
    view.clock_actor = {2};
    view.clock_action = lan::speed_action_text(true, std::int64_t{2} << 24);
    unsigned reads = 0;
    const auto read = [&] { ++reads; return view; };
    std::string line;
    const std::uint64_t since = 4; // four clock events happened in the galaxy before the battle opened
    expect(hud::battle_speed_notice(4, since, 0, read, players, line) == 0 && reads == 0 && line.empty(),
        "an event from before the battle is never read or shown");
    auto known = hud::battle_speed_notice(5, since, 0, read, players, line);
    expect(known == 5 && reads == 1 && line == std::string(512, 'L') + " set the battle speed to 2x", "a new battle speed event is read once");
    for (int refresh = 0; refresh < 10000; ++refresh) {
        std::string unchanged;
        known = hud::battle_speed_notice(5, since, known, read, players, unchanged);
        expect(unchanged.empty(), "an unchanged count fills nothing");
    }
    expect(known == 5 && reads == 1, "10000 refreshes with an unchanged count read the view no more");
    view.clock_action = "paused";
    line.clear();
    expect(hud::battle_speed_notice(6, since, known, read, players, line) == 6 && reads == 2 && line.empty(),
        "a pause is taken (read once) but names no speed change");
    view.clock_actor = {9};
    view.clock_action = lan::speed_action_text(true, std::int64_t{1} << 24);
    expect(hud::battle_speed_notice(7, since, 6, read, players, line) == 7 && line == "Player 9 set the battle speed to 1x",
        "an unknown seat falls back to its number");
}
// #8803: the players list of a multiplayer galaxy map: who is on it, in which order, in which state; never a fogged fact.
void players_list() {
    namespace lan = eawr::presentation::godot_backend;
    namespace gv = eawr::viewer::galactic;
    using eawr::sim::SeatId;
    using eawr::sim::SeatKind;
    using eawr::sim::galactic::Seat;
    const auto seat = [](std::uint32_t id, std::uint32_t player, SeatKind kind, std::uint32_t slot, bool active = true) {
        Seat row; row.seat_id = SeatId{id}; row.player = player; row.kind = kind; row.lobby_slot = slot; row.active = active;
        return row;
    };
    // Seats in a scrambled order: two AI factions, a co-op pair on faction 3, hosts and guests, a neutral seat and a script seat.
    const std::vector<Seat> seats{seat(9, 5, SeatKind::ai, 0), seat(2, 3, SeatKind::human, 1), seat(1, 2, SeatKind::human, 0),
        seat(3, 3, SeatKind::human, 2), seat(7, 4, SeatKind::ai, 0), seat(8, 0, SeatKind::human, 0), seat(10, 6, SeatKind::script, 0)};
    const std::vector<gv::LanPlayer> players{{0, SeatId{1}, "Host", "Empire", ""}, {1, SeatId{2}, "Guest B", "Rebel", ""},
        {2, SeatId{3}, "Guest C", "Rebel", ""}};
    const auto faction_of = [](eawr::sim::galactic::PlayerId player) -> std::optional<gv::LanRosterFaction> {
        if (player == 5) return std::nullopt; // a faction the map cannot name
        return gv::LanRosterFaction{player == 2 ? "Empire" : player == 3 ? "Rebel" : "Underworld",
            {static_cast<std::uint8_t>(player * 10), 20, 30}};
    };
    // The words come from the text table (spelled here as the built-in table has them): a changed table changes the list.
    gv::LanRosterWords words;
    words.you = "You"; words.host = "Host"; words.waiting = "Waiting"; words.left_quit = "Left the game"; words.left_lost = "Lost connection";
    words.left = "Left"; words.ai = "AI"; words.computer = "Computer"; words.player = "Player"; words.team = "Team";
    words.seat_free = "Seat free"; words.last_played = "last played by"; words.remove = "Remove %s";
    expect(gv::lan_roster_word_keys.size() == 13 && gv::lan_roster_words([](std::string_view) { return std::string(); }).you == "TEXT_EAWR_ROSTER_YOU",
        "a word the table lacks shows as its key");
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    auto rows = gv::lan_roster_rows(seats, players, view, SeatId{2}, faction_of, words);
    auto team_row = rows[0];
    team_row.team = 2;
    expect(gv::lan_roster_status_text(team_row, words) == "Host, Team 2", "the available human side is shown as the team");
    auto team_seats = seats;
    team_seats[2].human_side_id = 2;
    const auto team_rows = gv::lan_roster_rows(team_seats, players, view, SeatId{2}, faction_of, words);
    expect(team_rows[0].team == 2, "the team follows the admitted seat's human side");
    const auto battle_rows = gv::battle_roster_rows(rows);
    expect(battle_rows.size() == rows.size() && battle_rows[0].host && battle_rows[1].local && battle_rows[1].seat_id == 2 && battle_rows[3].ai,
        "campaign battle roster carries the match seats and their identity tags");
    for (std::size_t index = 0; index < rows.size(); ++index)
        expect(battle_rows[index].faction == rows[index].faction,
            "campaign battle rows retain every human and AI faction for icon lookup");
    expect(battle_rows[1].colour && *battle_rows[1].colour == rows[1].colour && battle_rows[1].faction == rows[1].faction,
        "campaign battle roster carries each seat colour and faction");
    expect(rows.size() == 5, "five rows: three humans and two AI factions; neutral and script seats are not listed");
    expect(rows[0].name == "Host" && rows[1].name == "Guest B" && rows[2].name == "Guest C", "humans first, in lobby order");
    expect(rows[3].state == gv::LanRosterState::ai && rows[4].state == gv::LanRosterState::ai && rows[3].seat == SeatId{7}
        && rows[4].seat == SeatId{9}, "then the AI factions in seat order, each marked AI");
    expect(rows[0].host && !rows[1].host && rows[1].you && !rows[0].you, "host is the first peer; you is the local seat");
    expect(rows[0].faction == "Empire" && rows[0].colour == std::array<std::uint8_t, 3>{20, 20, 30}, "faction name and map colour");
    expect(rows[4].faction == "Player 5" && rows[4].colour == std::array<std::uint8_t, 3>{255, 255, 255}, "an unnameable faction is named by its number, in white");
    // The chips of humans who share a faction: one colour per player for the whole match (the colours a battle draws them in), not
    // the faction colour for both. Lone humans, AI rows and seats of other factions keep the faction colour.
    {
        using Look = eawr::presentation::ui::GcSideLook;
        const std::array<std::array<std::uint8_t, 3>, 2> palette{{{237, 78, 78}, {78, 150, 237}}};
        const auto look_of = [](eawr::sim::galactic::PlayerId) -> std::optional<Look> {
            return Look{std::array<std::uint8_t, 3>{200, 30, 30}, std::array<std::uint8_t, 3>{200, 30, 30}, {}};
        };
        const auto shared = gv::lan_roster_seat_colours(seats, {}, look_of, palette);
        expect(shared.size() == 2 && shared.at(SeatId{2}) == std::array<std::uint8_t, 3>{200, 30, 30}
                && shared.at(SeatId{3}) == std::array<std::uint8_t, 3>{78, 150, 237},
            "the first human of the shared faction takes its colour, the second a distinct palette colour");
        const std::vector<Seat> versus{seat(11, 2, SeatKind::human, 0), seat(12, 2, SeatKind::human, 1),
            seat(13, 3, SeatKind::human, 2), seat(14, 3, SeatKind::human, 3)};
        const std::map<SeatId, std::array<std::uint8_t, 3>> both{{SeatId{11}, {1, 2, 3}}, {SeatId{12}, {4, 5, 6}},
            {SeatId{13}, {7, 8, 9}}, {SeatId{14}, {10, 11, 12}}};
        const auto versus_rows = gv::lan_roster_rows(versus, players, view, SeatId{11}, faction_of, words, both);
        expect(versus_rows[1].colour == both.at(SeatId{12}) && versus_rows[3].colour == std::array<std::uint8_t, 3>{30, 20, 30},
            "2 versus 2: only the viewer's faction gets match colours");
        expect(gv::lan_roster_seat_colours(seats, {SeatId{2}}, look_of, palette).empty(), "one human left: plain again");
        const auto coloured = gv::lan_roster_rows(seats, players, view, SeatId{2}, faction_of, words, shared);
        expect(coloured[1].colour == shared.at(SeatId{2}) && coloured[2].colour == shared.at(SeatId{3}) && coloured[0].colour == rows[0].colour
                && coloured[3].colour == rows[3].colour,
            "the chips of the shared faction follow the match colours; every other row keeps the faction colour");
    }
    // A joiner with a real home faction (3, its own look): its list chip stays the home faction colour, its battle colour is the next
    // free colour of the side it joined (faction 2), and the list and the battle read the same galaxy looks.
    {
        namespace ui = eawr::presentation::ui;
        namespace tac = eawr::sim::tactical;
        using Rgb = std::array<std::uint8_t, 3>;
        const Rgb red{252, 1, 1}, blue{7, 134, 252}, orange{237, 149, 78};
        const std::array<Rgb, 6> palette{{{78, 150, 237}, {237, 78, 78}, {119, 237, 78}, {237, 149, 78}, {111, 217, 224}, {224, 111, 209}}};
        std::map<eawr::sim::galactic::PlayerId, ui::GcSideLook> galaxy_looks{{2, {red, red, {}}}, {3, {orange, orange, {}}}, {4, {blue, blue, {}}}};
        const std::vector<Seat> match{seat(21, 2, SeatKind::human, 0), seat(22, 2, SeatKind::human, 1), seat(23, 3, SeatKind::human, 2),
            seat(24, 4, SeatKind::human, 3)};
        const auto look_of = [&](eawr::sim::galactic::PlayerId player) -> std::optional<ui::GcSideLook> {
            const auto found = galaxy_looks.find(player);
            return found == galaxy_looks.end() ? std::nullopt : std::optional<ui::GcSideLook>{found->second};
        };
        const auto home_faction_of = [&](eawr::sim::galactic::PlayerId player) -> std::optional<gv::LanRosterFaction> {
            const auto look = look_of(player);
            if (!look || !look->main) return std::nullopt;
            return gv::LanRosterFaction{"Faction " + std::to_string(player), *look->main};
        };
        // The joiner (seat 23, home faction 3) fights on faction 2's side; seat 24 is the enemy.
        tac::BattleControllerPolicy policy;
        policy.seats = {{SeatId{21}, 2, SeatKind::human, true}, {SeatId{22}, 2, SeatKind::human, true},
            {SeatId{23}, 2, SeatKind::human, true}, {SeatId{24}, 4, SeatKind::human, true}};
        policy.factions = {{2, tac::FactionController::humans}, {4, tac::FactionController::humans}};
        const std::map<eawr::sim::galactic::PlayerId, tac::TeamId> teams{{2, 1}, {4, 2}};
        const auto list_colours = gv::lan_roster_seat_colours(match, {}, look_of, palette);
        const auto list = gv::lan_roster_rows(match, players, view, SeatId{21}, home_faction_of, words, list_colours);
        const auto battle_match = ui::gc_match_colours(match, galaxy_looks, palette);
        const auto battle = ui::gc_side_colours(match, policy, 2, galaxy_looks, teams, false, palette, battle_match);
        const auto battle_list = gv::battle_roster_rows(list);
        expect(battle_list.size() == 4 && battle_list[2].seat_id == 23 && battle.seats.contains(SeatId{battle_list[2].seat_id}),
            "the multiplayer campaign battle overview retains the seat used by the battle colour table");
        expect(list.size() == 4 && list[2].seat == SeatId{23} && list[2].colour == orange,
            "the joiner's list chip is its home faction colour");
        expect(list[0].colour == battle.seats.at(SeatId{21}) && list[1].colour == battle.seats.at(SeatId{22}),
            "the own side's list chips are its battle colours");
        expect(battle.seats.at(SeatId{23}) != orange && battle.seats.at(SeatId{23}) != battle.seats.at(SeatId{21})
                && battle.seats.at(SeatId{23}) != battle.seats.at(SeatId{22}),
            "the joiner's battle colour is the next free colour of the joined side, not its home colour");
        namespace chat = eawr::presentation::ui::match_chat;
        const std::vector<gv::LanPlayer> identities{{2, SeatId{21}, "host", "", ""},
            {0, SeatId{22}, "mate", "", ""}, {3, SeatId{23}, "joiner", "", ""}};
        const auto peers = gv::battle_chat_seats(identities);
        std::vector<chat::SeatColour> chat_colours;
        auto colour_of = [&](SeatId seat_id, eawr::sim::tactical::PlayerId owner) -> chat::SeatColour {
            if (owner == 2) return battle.seats.at(seat_id);
            return orange;
        };
        gv::update_battle_chat_colours(chat_colours, peers, &policy, match, colour_of);
        chat::Row chat_line{};
        chat_line.sender = 3;
        const auto joiner_colour = chat_colours[3];
        expect(joiner_colour && *joiner_colour == battle.seats.at(SeatId{23}) && *joiner_colour != orange
                && chat::row_seat_colour(chat_line, chat_colours) == joiner_colour,
            "a joining co-op player's chat follows the battle seat colour rather than the home faction");
        policy.seats[2].active = false;
        gv::update_battle_chat_colours(chat_colours, peers, &policy, match, colour_of);
        expect(chat::row_seat_colour(chat_line, chat_colours) == joiner_colour,
            "the departure notice and previous lines retain the remote joiner's last battle colour");
        std::vector<chat::SeatColour> empty_cache;
        SeatId resolved_seat{};
        eawr::sim::tactical::PlayerId resolved_owner{};
        gv::update_battle_chat_colours(empty_cache, peers, &policy, match,
            [&](SeatId seat_id, eawr::sim::tactical::PlayerId owner) -> chat::SeatColour {
                if (seat_id == SeatId{23}) { resolved_seat = seat_id; resolved_owner = owner; }
                return colour_of(seat_id, owner);
            });
        expect(resolved_seat == SeatId{23} && resolved_owner == 3 && chat::row_seat_colour(chat_line, empty_cache) == orange,
            "a departed remote sender without a cached battle colour resolves its original seat owner and fallback colour");
        policy.seats[2].active = true;
        std::array<lan::LanRosterSeat, 3> skirmish{};
        skirmish[0].player = 22; skirmish[1].player = 21; skirmish[2].player = 23;
        const auto skirmish_colours = chat::roster_peer_colours(skirmish,
            [&](eawr::sim::tactical::PlayerId player) -> chat::SeatColour { return battle.seats.at(SeatId{player}); });
        expect(skirmish_colours[0] == battle.seats.at(SeatId{22}) && skirmish_colours[2] == joiner_colour,
            "skirmish chat indexes colours by roster peer position");
        // Differing battle looks never reach the list or the battle: both are built from the galaxy's looks, so changing a
        // fighter's battle-only look cannot move either result (the battle takes `options_.colour_looks` as handed over).
        auto other = galaxy_looks;
        other.at(4).main = other.at(4).plain = battle_match.at(SeatId{22}); // the enemy now looks like the mate
        expect(ui::gc_match_colours(match, other, palette) != battle_match
                && gv::lan_roster_seat_colours(match, {}, look_of, palette) == list_colours,
            "the list and the battle use the galaxy looks; another look is another table");
    }
    expect(gv::lan_roster_status_text(rows[0], words) == "Host" && gv::lan_roster_status_text(rows[1], words) == "You"
        && gv::lan_roster_status_text(rows[2], words).empty() && gv::lan_roster_status_text(rows[3], words) == "AI", "status words");
    // The clock waits for a peer; a seat leaves on purpose; another loses its connection.
    view.phase = lan::GalacticLanPhase::waiting_for_peer; view.waiting_for = {1};
    view.departed = {SeatId{3}}; view.departed_quit = {SeatId{3}};
    rows = gv::lan_roster_rows(seats, players, view, SeatId{2}, faction_of, words);
    expect(rows[1].state == gv::LanRosterState::waiting && gv::lan_roster_status_text(rows[1], words) == "You, Waiting", "waiting is named");
    expect(rows[2].state == gv::LanRosterState::left_quit && gv::lan_roster_status_text(rows[2], words) == "Left the game", "a deliberate leave");
    // #11147: a departed human's row says the seat is free and who had it, on the galaxy list and on the battle list.
    expect(rows[2].free_label == "Seat free - Rebel (last played by Guest C)" && rows[1].free_label.empty(), "the free seat's words");
    expect(gv::battle_roster_rows(rows)[2].name == rows[2].free_label && gv::battle_roster_rows(rows)[1].name == "Guest B",
        "the battle list shows the free seat too");
    const auto board = gv::lan_roster_board_rows(rows, words);
    expect(std::count_if(board.begin(), board.end(), [&](const auto& line) { return line.columns[1] == rows[2].free_label && line.wide; }) == 1,
        "the board writes it once, across the name and faction columns");
    view.departed_quit.clear(); view.departed_lost = {SeatId{3}};
    rows = gv::lan_roster_rows(seats, players, view, SeatId{2}, faction_of, words);
    expect(rows[2].state == gv::LanRosterState::left_lost && gv::lan_roster_status_text(rows[2], words) == "Lost connection", "a lost connection");
    view.departed_lost.clear();
    rows = gv::lan_roster_rows(seats, players, view, SeatId{2}, faction_of, words);
    expect(rows[2].state == gv::LanRosterState::left, "a departure the match did not record is plainly 'Left'");
    // A seat that is inactive in the saved roster is gone even before any departure is agreed.
    auto inactive = seats;
    inactive[3] = seat(3, 3, SeatKind::human, 2, false);
    view.departed.clear();
    rows = gv::lan_roster_rows(inactive, players, view, SeatId{2}, faction_of, words);
    expect(rows[2].state == gv::LanRosterState::left, "an inactive seat is listed as left");
    // A human with no lobby identity is "Player N"; no roster at all is no rows.
    rows = gv::lan_roster_rows(seats, std::span<const gv::LanPlayer>{}, view, SeatId{2}, faction_of, words);
    expect(rows[1].name == "Player 2" && !rows[0].host, "a seat the lobby did not name gets a numbered name");
    expect(gv::lan_roster_rows(std::span<const Seat>{}, players, view, SeatId{2}, faction_of, words).empty(), "no seats, no rows");
    // Hot join A4: a human took the computer's faction, so the computer's seat rests and is no row; it is one again when the human leaves.
    auto taken = seats;
    for (auto& row : taken) if (row.seat_id == SeatId{7}) row.active = false;
    taken.push_back(seat(12, 4, SeatKind::human, 5));
    rows = gv::lan_roster_rows(taken, players, view, SeatId{2}, faction_of, words);
    expect(rows.size() == 5 && std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.seat == SeatId{7}; }), "a computer that rests is not listed");
    for (auto& row : taken) if (row.seat_id == SeatId{7}) row.active = true; else if (row.seat_id == SeatId{12}) row.active = false;
    rows = gv::lan_roster_rows(taken, players, view, SeatId{2}, faction_of, words);
    expect(rows.size() == 6 && std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.seat == SeatId{7} && row.state == gv::LanRosterState::ai; }), "it plays on after the human");
    // Another language: the states and the AI name follow the table.
    gv::LanRosterWords french = words;
    french.you = "Vous"; french.left_quit = "A quittÃ©"; french.computer = "Ordinateur"; french.player = "Joueur";
    rows = gv::lan_roster_rows(seats, std::span<const gv::LanPlayer>{}, view, SeatId{2}, faction_of, french);
    expect(rows[1].name == "Joueur 2" && gv::lan_roster_status_text(rows[1], french) == "Vous" && rows[3].name == "Ordinateur"
        && rows[4].faction == "Joueur 5", "the words come from the table");
    // The fingerprint: equal for an equal roster, different for any change the list shows, so the viewer builds rows only then.
    const auto local = SeatId{2};
    view = lan::GalacticLanView{}; view.phase = lan::GalacticLanPhase::running;
    const auto base = gv::lan_roster_signature(seats, view, local);
    expect(base == gv::lan_roster_signature(seats, view, local), "an unchanged roster has an unchanged fingerprint");
    auto changed = view; changed.waiting_for = {1};
    expect(gv::lan_roster_signature(seats, changed, local) != base, "a wait changes it");
    changed = view; changed.departed = {SeatId{3}};
    expect(gv::lan_roster_signature(seats, changed, local) != base, "a departure changes it");
    changed.departed_quit = {SeatId{3}};
    expect(gv::lan_roster_signature(seats, changed, local) != gv::lan_roster_signature(seats, view, local), "the reason of a departure changes it");
    auto fewer = seats; fewer[3] = seat(3, 3, SeatKind::human, 2, false);
    expect(gv::lan_roster_signature(fewer, view, local) != base, "a seat going inactive changes it");
    expect(gv::lan_roster_signature(seats, view, SeatId{1}) != base, "the local seat changes it");
    // Long names are cut at a code point, never in the middle of one.
    expect(gv::lan_roster_clip("short", 22) == "short", "a name that fits is kept");
    expect(gv::lan_roster_clip("abcdefghijklmnopqrstuvwx", 10) == "abcdefg...", "a long name ends in three dots within the limit");
    const std::string accents = "\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251"; // eight two-byte characters
    expect(gv::lan_roster_clip(accents, 6) == "\303\251\303\251\303\251...", "a multi-byte name is cut between characters");
    expect(gv::lan_roster_clip(accents, 8) == accents, "exactly the limit is kept");
}

// Owner 12-03: the galaxy Players list groups the players of one faction under one faction line (name and chip once).
void players_list_grouping() {
    namespace gv = eawr::viewer::galactic;
    namespace ui = eawr::presentation::ui;
    namespace lan = eawr::presentation::godot_backend;
    using eawr::sim::SeatId;
    using eawr::sim::SeatKind;
    using eawr::sim::galactic::Seat;
    using Kind = ui::RosterLineKind;
    const auto line = [](Kind kind, std::size_t row, std::size_t count = 1) { return ui::RosterLine{kind, row, count}; };
    // The pure helper: groups by first appearance, rows keep their order, a lone row is untouched.
    expect(ui::roster_group_lines(std::vector<int>{}).empty(), "no rows, no lines");
    expect(ui::roster_group_lines(std::vector<int>{3, 2, 4}) == std::vector<ui::RosterLine>{line(Kind::single, 0), line(Kind::single, 1), line(Kind::single, 2)},
        "no shared faction: the list is exactly the rows, in order");
    expect(ui::roster_group_lines(std::vector<int>{3, 2, 3, 4})
            == std::vector<ui::RosterLine>{line(Kind::header, 0, 2), line(Kind::member, 0), line(Kind::member, 2), line(Kind::single, 1), line(Kind::single, 3)},
        "two humans of one faction: one faction line, both under it; the groups follow the first row of each");
    expect(ui::roster_group_lines(std::vector<std::string>{"a", "a", "a"})
            == std::vector<ui::RosterLine>{line(Kind::header, 0, 3), line(Kind::member, 0), line(Kind::member, 1), line(Kind::member, 2)},
        "any equality-comparable key groups, a faction of three lists its three");
    // The owner's K1203 list: Rebel host, Empire (you), a second Rebel, then an Underworld AI.
    const auto seat = [](std::uint32_t id, std::uint32_t player, SeatKind kind, std::uint32_t slot, bool active = true) {
        Seat row; row.seat_id = SeatId{id}; row.player = player; row.kind = kind; row.lobby_slot = slot; row.active = active;
        return row;
    };
    const std::vector<Seat> coop{seat(1, 3, SeatKind::human, 0), seat(2, 2, SeatKind::human, 1), seat(3, 3, SeatKind::human, 2),
        seat(4, 4, SeatKind::ai, 0)};
    const std::vector<gv::LanPlayer> players{{0, SeatId{1}, "Fordo #2", "Rebel", ""}, {1, SeatId{2}, "Fordo #3", "Empire", ""},
        {2, SeatId{3}, "Fordo", "Rebel", ""}};
    const auto faction_of = [](eawr::sim::galactic::PlayerId player) -> std::optional<gv::LanRosterFaction> {
        return gv::LanRosterFaction{player == 2 ? "Empire" : player == 3 ? "Rebel" : player == 4 ? "Underworld" : "Hutts",
            {static_cast<std::uint8_t>(player * 10), 20, 30}};
    };
    gv::LanRosterWords words;
    words.you = "You"; words.host = "Host"; words.waiting = "Waiting"; words.left_quit = "Left the game"; words.left_lost = "Lost connection";
    words.left = "Left"; words.ai = "AI"; words.computer = "Computer"; words.player = "Player";
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    auto rows = gv::lan_roster_rows(coop, players, view, SeatId{2}, faction_of, words);
    expect(rows.size() == 4 && rows[0].name == "Fordo #2" && rows[1].name == "Fordo #3" && rows[2].name == "Fordo" && rows[3].state == gv::LanRosterState::ai,
        "the rows themselves keep their order: humans in lobby order, then the AI factions");
    expect(gv::lan_roster_lines(rows) == std::vector<ui::RosterLine>{line(Kind::header, 0, 2), line(Kind::member, 0), line(Kind::member, 2),
                                                                      line(Kind::single, 1), line(Kind::single, 3)},
        "the owner's list: one Rebel line with both Rebel humans under it, then Empire and the Underworld AI as before");
    expect(rows[0].faction_colour == rows[0].colour && rows[2].faction_colour == rows[2].colour && !rows[0].match_colour && !rows[2].match_colour,
        "the viewer is on another faction: the Rebel humans carry no match colour, only the faction colour");
    // The viewer's own faction: its humans keep their own match colours (#9309); the faction line keeps the faction colour.
    const std::map<SeatId, std::array<std::uint8_t, 3>> mates{{SeatId{1}, {1, 2, 3}}, {SeatId{3}, {4, 5, 6}}, {SeatId{2}, {7, 8, 9}}};
    rows = gv::lan_roster_rows(coop, players, view, SeatId{1}, faction_of, words, mates);
    expect(rows[0].match_colour && rows[0].colour == mates.at(SeatId{1}) && rows[2].match_colour && rows[2].colour == mates.at(SeatId{3})
            && rows[0].faction_colour == std::array<std::uint8_t, 3>{30, 20, 30} && rows[2].faction_colour == rows[0].faction_colour,
        "own faction: each human keeps its own match colour, the faction colour stays the faction line's");
    expect(!rows[1].match_colour && rows[1].colour == rows[1].faction_colour && !rows[3].match_colour,
        "other factions' rows (a lone Empire human, the AI) are untouched");
    // Three human factions, several humans each; two seats are gone, one is waited for: membership never follows the state.
    const std::vector<Seat> three{seat(1, 2, SeatKind::human, 0), seat(2, 3, SeatKind::human, 1), seat(3, 4, SeatKind::human, 2),
        seat(4, 2, SeatKind::human, 3), seat(5, 3, SeatKind::human, 4), seat(6, 4, SeatKind::human, 5), seat(7, 3, SeatKind::human, 6),
        seat(8, 5, SeatKind::ai, 0)};
    const std::vector<gv::LanPlayer> more{{0, SeatId{1}, "A", "", ""}, {1, SeatId{2}, "B", "", ""}, {2, SeatId{3}, "C", "", ""},
        {3, SeatId{4}, "D", "", ""}, {4, SeatId{5}, "E", "", ""}, {5, SeatId{6}, "F", "", ""}, {6, SeatId{7}, "G", "", ""}};
    view.waiting_for = {4};
    view.departed = {SeatId{2}, SeatId{3}}; view.departed_quit = {SeatId{2}}; view.departed_lost = {SeatId{3}};
    rows = gv::lan_roster_rows(three, more, view, SeatId{1}, faction_of, words);
    const auto lines = gv::lan_roster_lines(rows);
    expect(rows.size() == 8 && lines.size() == 8 + 3, "eight rows, three faction lines");
    const std::vector<ui::RosterLine> expected{line(Kind::header, 0, 2), line(Kind::member, 0), line(Kind::member, 3),
        line(Kind::header, 1, 3), line(Kind::member, 1), line(Kind::member, 4), line(Kind::member, 6),
        line(Kind::header, 2, 2), line(Kind::member, 2), line(Kind::member, 5), line(Kind::single, 7)};
    expect(lines == expected, "three human factions: each listed once, in order of their first human, then the AI");
    expect(rows[1].state == gv::LanRosterState::left_quit && rows[2].state == gv::LanRosterState::left_lost
            && rows[4].state == gv::LanRosterState::waiting && gv::lan_roster_status_text(rows[0], words) == "You, Host",
        "the tags (You, Host, Waiting, Left, Lost connection) stay on the player rows");
    // Everyone of a faction gone: the faction stays one line with its players (no reflow, the viewer dims it).
    view.departed = {SeatId{2}, SeatId{5}, SeatId{7}}; view.departed_quit = {SeatId{2}, SeatId{5}, SeatId{7}}; view.departed_lost.clear();
    rows = gv::lan_roster_rows(three, more, view, SeatId{1}, faction_of, words);
    expect(gv::lan_roster_lines(rows) == expected && rows[1].state == gv::LanRosterState::left_quit && rows[4].state == gv::LanRosterState::left_quit
            && rows[6].state == gv::LanRosterState::left_quit,
        "a faction whose humans all left keeps its line and its players, all marked left");
    // What the board draws for those lines (the command-bar route): one CompactPlayerRow per line.
    {
        const auto board = gv::lan_roster_board_rows(rows, words);
        expect(board.size() == 11, "one board row per line");
        // Rebel (header + two players) is the second faction line; the viewer's Empire members are rows 0 and 3 of `rows`.
        expect(board[0].wide && board[0].faction_icon == "Empire" && board[0].columns[1] == "Empire" && board[0].colour == rows[0].faction_colour
                && !board[0].indented && board[0].columns[3].empty() && board[0].columns[2].empty(),
            "a faction line is its icon, its chip and its name once, running on through the faction column");
        expect(board[1].indented && !board[1].wide && board[1].faction_icon.empty() && board[1].columns[1] == "A"
                && board[1].columns[3] == "You, Host" && !board[1].colour,
            "a grouped player is its name, indented, with its tags and no chip");
        expect(!board[0].dimmed && !board[1].dimmed && !board[2].dimmed && !board[7].dimmed && !board[10].dimmed,
            "a faction with a player still in is not dimmed");
        expect(board[3].wide && board[3].dimmed && board[4].dimmed && board[5].dimmed && board[6].dimmed,
            "a faction whose humans all left is dimmed with its players");
        expect(!board[10].indented && !board[10].wide && board[10].faction_icon == "Hutts" && board[10].columns[1] == "Computer"
                && board[10].columns[2] == "Hutts" && board[10].columns[3] == "AI" && board[10].colour == rows[7].colour,
            "a lone row is icon, chip, name, faction and state");
        // The viewer's own faction keeps each human's match colour next to the name (GLR-09).
        const std::map<SeatId, std::array<std::uint8_t, 3>> mine{{SeatId{1}, {1, 2, 3}}, {SeatId{4}, {4, 5, 6}}};
        const auto own = gv::lan_roster_board_rows(gv::lan_roster_rows(three, more, view, SeatId{1}, faction_of, words, mine), words);
        expect(own[1].colour == std::optional<std::array<std::uint8_t, 3>>{{1, 2, 3}} && own[2].colour == std::optional<std::array<std::uint8_t, 3>>{{4, 5, 6}}
                && !own[5].colour, "only the viewer's own faction shows player colours");
    }
    // A single human of a faction who then has no mate (only one seat left) stays one plain line.
    expect(gv::lan_roster_lines(gv::lan_roster_rows(std::vector<Seat>{seat(1, 2, SeatKind::human, 0), seat(2, 3, SeatKind::human, 1)},
               more, lan::GalacticLanView{}, SeatId{1}, faction_of, words))
            == std::vector<ui::RosterLine>{line(Kind::single, 0), line(Kind::single, 1)},
        "one human per faction: the list looks as it did before grouping");
    // The capture fixtures draw the same grouping.
    const auto fixture = gv::lan_roster_fixture_set_rows("coop", words);
    expect(fixture.size() == 4 && gv::lan_roster_lines(fixture).size() == 5 && gv::lan_roster_lines(gv::lan_roster_fixture_set_rows("three", words)).size() == 9
            && gv::lan_roster_fixture_set_rows("none", words).empty(),
        "the coop and three fixtures group; an unknown fixture name is empty");
}

// Hot join PR A: the Rejoin entry and the progress screen read the view; nothing here needs Godot.
void rejoin_screen() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    using Stage = lan::GalacticLanRejoinStage;
    const std::vector<hud::LanPlayer> three{
        {0, {2}, "Leia", "Rebel", "AI takes over Rebel"},
        {1, {7}, "Piett", "Empire", "AI takes over Empire"},
        {2, {9}, "Tarkin", "Empire", "AI takes over Empire"}};
    lan::GalacticLanView view;
    expect(!hud::lan_rejoin_screen(view, three, false).shown, "a running match shows no rejoin screen");
    // The player lost the connection: the entry names the choice and offers the button.
    view.phase = lan::GalacticLanPhase::ended; view.reason = lan::GalacticLanReason::link_lost; view.rejoin.offered = true;
    auto entry = hud::lan_rejoin_screen(view, three, false);
    expect(entry.shown && entry.button && entry.lost && entry.quit && !entry.progress, "the lost connection offers the Rejoin button");
    expect(entry.detail.find("Rejoin") != std::string::npos, "the entry explains the choice");
    expect(hud::lan_notice(view, three).find("Rejoin is disabled") == std::string::npos, "no stale text on a lost connection");
    // Online (hot join PR E): the player's own match has not given the others up yet, so the entry is there before it ended;
    // a press while the player's own repair runs shows the progress, not the entry.
    auto waiting_online = lan::GalacticLanView{}; waiting_online.phase = lan::GalacticLanPhase::waiting_for_peer; waiting_online.rejoin.offered = true;
    const auto early = hud::lan_rejoin_screen(waiting_online, three, false);
    expect(early.shown && early.button && early.lost && early.detail.find("Rejoin to reconnect now") != std::string::npos
        && early.detail.find("waiting for you") == std::string::npos,
        "the Rejoin button is offered before the match ended, without claiming the others still wait");
    waiting_online.rejoin.retrying = true;
    const auto retrying = hud::lan_rejoin_screen(waiting_online, three, false);
    expect(retrying.button && retrying.detail.find("Still trying") != std::string::npos,
        "after an attempt that failed for the network the entry says it is still trying");
    waiting_online.rejoin.offered = false;
    expect(!hud::lan_rejoin_screen(waiting_online, three, false).shown, "no entry without an offer, whatever the phase");
    // Two players: the guest gets Rejoin and "continue alone"; the choice stays when no return is possible and while one is tried.
    const std::vector<hud::LanPlayer> pair{three.begin(), three.begin() + 2};
    expect(!entry.alone, "a match of three or more has no continue alone");
    auto two = view; two.rejoin.can_continue_alone = true;
    const auto choice = hud::lan_rejoin_screen(two, pair, false);
    expect(choice.shown && choice.button && choice.alone && choice.quit && choice.lost, "the guest of two chooses between Rejoin, continue alone and Quit");
    expect(choice.detail.find("The host keeps the campaign") != std::string::npos && choice.detail.find("can not be joined again") != std::string::npos,
        "the choice says what it costs");
    // The notice beside the choice names a lost connection; the match has not ended for a player who can still come back.
    two.message = "The connection to the host was lost.";
    expect(hud::lan_notice(two, pair) == "Connection lost.", "a guest that can rejoin does not read that the match ended");
    expect(hud::lan_notice(view, three) == "Connection lost.", "nor does the dropped player of three or more");
    {
        auto over = view; over.rejoin = {}; over.rejoin.unavailable = "quarantined";
        expect(hud::lan_notice(over, three).find("Galactic match ended: connection lost.") == 0, "without a way back the match did end");
    }
    // Online the host of two holds the game for the guest (#11358): the same three choices while both wait.
    {
        auto held = lan::GalacticLanView{}; held.phase = lan::GalacticLanPhase::connecting;
        held.rejoin.offered = held.rejoin.can_continue_alone = held.rejoin.host_waits = true;
        held.disconnect.waited_ms = 20'000; held.disconnect.peers.push_back(lan::GalacticLanPeerWait{0, true, true, 20'000, 5'000, true, false});
        const auto choice_now = hud::lan_rejoin_screen(held, pair, false);
        expect(choice_now.shown && choice_now.button && choice_now.alone && choice_now.quit && choice_now.lost
            && choice_now.detail == "The host waits up to 60 s for you. Rejoin to reconnect now, wait for the connection to return, or continue alone in a campaign of your own.",
            "the guest of two chooses while the host waits");
        const auto words = hud::lan_disconnect_words([](std::string_view key) { return std::string(key); });
        hud::LanDisconnectModel model;
        expect(!model.update(held, pair, words, 0).shown, "the guest's own screen replaces the waiting dialog");
        held.rejoin.host_waits = false;
        expect(hud::lan_rejoin_screen(held, pair, false).detail.find("The host keeps the campaign. Rejoin") == 0, "after the minute it no longer says that the host waits");
        held.rejoin.holder = 1; // the host left earlier and another player holds the campaign (#11439)
        expect(hud::lan_rejoin_screen(held, three, false).detail.find(three[1].player + " keeps the campaign. Rejoin") == 0, "then the player who keeps the campaign is named");
        held.rejoin.holder = 0;
        held.rejoin.offered = false;
        const auto no_way = hud::lan_rejoin_screen(held, pair, false);
        expect(no_way.shown && !no_way.button && no_way.alone && no_way.detail.find("Rejoin") == std::string::npos, "continue alone stays without a Rejoin");
    }
    two.rejoin.offered = false; two.rejoin.unavailable = "no_base";
    const auto only_alone = hud::lan_rejoin_screen(two, pair, false);
    expect(only_alone.shown && !only_alone.button && only_alone.alone && only_alone.detail.find("Rejoin") == std::string::npos,
        "without a base to return from only continue alone is left");
    two = view; two.rejoin.offered = false; two.rejoin.can_continue_alone = true; two.rejoin.stage = Stage::waiting;
    expect(hud::lan_rejoin_screen(two, pair, false).alone, "a guest waiting for a host that is gone may stop waiting");
    two = view; two.rejoin = {}; two.rejoin.unavailable = "two_player";
    expect(!hud::lan_rejoin_screen(two, pair, false).shown && hud::lan_notice(two, pair).find("this two-player match is over") != std::string::npos,
        "a two-player match that is over offers nothing and says so");
    for (const auto* code : {"divergent", "quarantined", "seat_released", "no_base"})
        expect(!hud::lan_rejoin_unavailable_line(code).empty(), "every unavailable reason has plain words");
    expect(hud::lan_rejoin_unavailable_line("seat_released").find("the room no longer holds your seat") != std::string::npos,
        "a returner whose relay hold ran out is told the room no longer holds the seat");
    // The stages, in the order a rejoin takes them.
    view.rejoin.offered = false; view.rejoin.source = 1; view.rejoin.elapsed_ms = 4400;
    view.rejoin.stage = Stage::waiting;
    expect(hud::lan_rejoin_screen(view, three, false).detail.find("Reconnecting") != std::string::npos, "waiting names the reconnect");
    view.rejoin.stage = Stage::requesting;
    auto requesting = hud::lan_rejoin_screen(view, three, false);
    expect(requesting.shown && !requesting.button && requesting.detail.find("Piett") != std::string::npos, "requesting names the source player");
    expect(requesting.timing.find("Elapsed: 4 s") != std::string::npos, "the elapsed time is shown in whole seconds");
    view.rejoin.stage = Stage::receiving; view.rejoin.received_bytes = 262144; view.rejoin.total_bytes = 1048576;
    auto receiving = hud::lan_rejoin_screen(view, three, false);
    expect(receiving.progress && *receiving.progress > 0.249 && *receiving.progress < 0.251, "the transfer reports a quarter done");
    expect(receiving.detail.find("256 KiB of 1024 KiB") != std::string::npos, "the transfer names bytes in KiB");
    view.rejoin.stage = Stage::restoring; view.rejoin.restore_step = 2; view.rejoin.restore_steps = 8;
    auto restoring = hud::lan_rejoin_screen(view, three, false);
    expect(restoring.progress && *restoring.progress > 0.249 && restoring.detail.find("step 2 of 8") != std::string::npos, "restore step is shown");
    view.rejoin.stage = Stage::catching_up; view.rejoin.base_tick = 3000; view.rejoin.fence_tick = 3300;
    auto catching = hud::lan_rejoin_screen(view, three, false);
    expect(catching.detail.find("to tick 3300") != std::string::npos && catching.timing.find("saved at tick 3000") != std::string::npos,
        "catch-up names the fence and the age of the base");
    view.rejoin.stage = Stage::syncing;
    expect(hud::lan_rejoin_screen(view, three, false).detail.find("every game agrees") != std::string::npos, "the final check is named");
    // Back in sync: a short line, only while it is recent.
    view.phase = lan::GalacticLanPhase::running; view.reason = lan::GalacticLanReason::none; view.rejoin = {};
    view.rejoin.synced_count = 1; view.rejoin.synced_tick = 3364; view.rejoin.synced_elapsed_ms = 7200;
    const auto synced = hud::lan_rejoin_screen(view, three, true);
    expect(synced.shown && !synced.button && synced.title == "Back in the match" && synced.detail.find("tick 3364") != std::string::npos
        && synced.timing == "Rejoin took 7 s.", "the return is announced with its time");
    const auto joined = hud::lan_rejoin_screen(view, three, true, true);
    expect(joined.title == "You joined the game" && joined.timing == "Joining took 7 s.", "a new person was never here before");
    expect(!hud::lan_rejoin_screen(view, three, false).shown, "the line goes away");
    // The survivors' notice: a lost connection of a larger match may come back, a deliberate leave may not.
    view.departed = {{7}}; view.departed_lost = {{7}}; view.phase = lan::GalacticLanPhase::departed;
    expect(hud::lan_notice(view, three).find("can rejoin") != std::string::npos, "survivors learn that a lost player can rejoin");
    view.departed_lost.clear(); view.departed_quit = {{7}};
    expect(hud::lan_notice(view, three).find("can rejoin") == std::string::npos, "a deliberate leave is final");
}

// #11147: the disconnect dialog: retail's popup after more than 3000 ms (WGUI-154), buttons 3000 ms after it opened
// (WGUI-156), bars over 15 s (WGUI-155), and our 60 s countdown.
// #11147: the host's Kick on the dialog, Remove on a free seat's row and what everybody reads afterwards.
void host_removal() {
    namespace lan = eawr::presentation::godot_backend;
    namespace hud = eawr::viewer::galactic;
    using eawr::sim::SeatId;
    const std::vector<hud::LanPlayer> players{{0, SeatId{1}, "Vader", "Empire", ""}, {1, SeatId{2}, "Piett", "Empire", ""},
        {2, SeatId{3}, "Tarkin", "Empire", "the computer takes over"}};
    auto words = hud::lan_disconnect_words([](std::string_view) { return std::string(); });
    expect(words.kick == "TEXT_EAWR_NET_KICK", "the Kick word comes from the text table");
    words.waiting_for = "Waiting for %s"; words.kick = "Kick"; words.kick_named = "Kick %s"; words.removing = "Removing...";
    words.player = "Player";
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::waiting_for_peer;
    view.disconnect.waited_ms = 4'000;
    view.disconnect.peers = {{1, false, false, 0}, {2, true, false, 4'000}};
    hud::LanDisconnectModel model;
    auto dialog = model.update(view, players, words, 1'000);
    expect(dialog.shown && !dialog.kick_peer, "no Kick button without the host's right");
    view.disconnect.peers[1].can_kick = true;
    dialog = model.update(view, players, words, 4'000);
    expect(dialog.kick_peer == std::optional<eawr::net::PeerIndex>{2} && dialog.kick_caption == "Kick" && !dialog.kick_enabled,
        "the host's Kick is greyed for 3 s after the dialog opened");
    dialog = model.update(view, players, words, 4'001);
    expect(dialog.kick_enabled && dialog.quit_enabled, "then it works");
    view.disconnect.peers[0].waited = true;
    expect(model.update(view, players, words, 4'002).kick_caption == "Kick Tarkin", "with two waited players the button names whom");
    view.disconnect.removing = true;
    dialog = model.update(view, players, words, 4'003);
    expect(dialog.countdown == "Removing..." && !dialog.kick_enabled, "a removal under way cannot be pressed again");

    // The notice: who was removed, instead of a lost connection, and it expires like the other departure lines.
    lan::GalacticLanView after;
    after.phase = lan::GalacticLanPhase::departed;
    after.departed = {SeatId{3}}; after.departed_lost = {SeatId{3}}; after.removed_by_host = {SeatId{3}};
    const auto text = hud::lan_notice(after, players);
    expect(text == "Tarkin was removed; the computer takes over", "others read that the player was removed");
    hud::LanNoticeModel notices;
    expect(notices.notice(after, players, 100) == text, "the removal line shows");
    expect(notices.notice(after, players, 100 + hud::LanNoticeModel::departure_notice_ms).empty(), "and expires");
    // A player who had quit long ago and is removed later gets the line too.
    lan::GalacticLanView later;
    later.phase = lan::GalacticLanPhase::departed;
    later.departed = {SeatId{3}}; later.departed_quit = {SeatId{3}};
    hud::LanNoticeModel free_seat;
    static_cast<void>(free_seat.notice(later, players, 100));
    later.removed_by_host = {SeatId{3}};
    expect(free_seat.notice(later, players, 60'000) == "Tarkin was removed; the computer takes over", "a later removal is said when it happens");
    // The removed player.
    lan::GalacticLanView out;
    out.phase = lan::GalacticLanPhase::ended; out.reason = lan::GalacticLanReason::removed; out.message = "diagnostic";
    expect(hud::lan_notice(out, players) == "You were removed from this game", "the removed player reads why");
    expect(!hud::lan_rejoin_screen(out, players, false).shown, "and is offered no Rejoin");

    // The free seat's Remove button: only the host's view, only once, never for the host's own row.
    using eawr::sim::galactic::Seat;
    const auto seat = [](std::uint32_t id, std::uint32_t slot, bool active) {
        Seat row; row.seat_id = SeatId{id}; row.player = 1; row.kind = eawr::sim::SeatKind::human; row.lobby_slot = slot; row.active = active;
        return row;
    };
    const std::vector<Seat> seats{seat(1, 0, true), seat(2, 1, true), seat(3, 2, false)};
    const auto faction_of = [](eawr::sim::galactic::PlayerId) -> std::optional<hud::LanRosterFaction> {
        return hud::LanRosterFaction{"Empire", {1, 2, 3}};
    };
    hud::LanRosterWords roster;
    roster.seat_free = "Seat free"; roster.last_played = "last played by"; roster.remove = "Remove %s";
    lan::GalacticLanView list;
    list.phase = lan::GalacticLanPhase::departed;
    list.departed = {SeatId{3}};
    const auto actions = [&](const lan::GalacticLanView& shown, const SeatId local) {
        std::vector<std::pair<std::string, std::int64_t>> found;
        for (const auto& line : hud::lan_roster_board_rows(hud::lan_roster_rows(seats, players, shown, local, faction_of, roster), roster))
            if (!line.action.empty()) found.emplace_back(line.action, line.action_id);
        return found;
    };
    expect(actions(list, SeatId{2}).empty(), "a guest has no Remove button");
    list.may_remove = true;
    expect(actions(list, SeatId{1}) == std::vector<std::pair<std::string, std::int64_t>>{{"Remove Tarkin", 3}}, "the host may remove the free seat's player");
    list.removed_by_host = {SeatId{3}};
    expect(actions(list, SeatId{1}).empty(), "once");
}

void disconnect_dialog() {
    namespace hud = eawr::viewer::galactic;
    namespace lan = eawr::presentation::godot_backend;
    const std::vector<hud::LanPlayer> players{
        {0, {2}, "Leia", "Rebel", ""}, {1, {7}, "Piett", "Empire", ""}, {2, {9}, "Tarkin", "Empire", ""}};
    // The words come from the text table (spelled here as the built-in table has them).
    const std::map<std::string_view, std::string> table{{"TEXT_EAWR_NET_WAITING_FOR", "Waiting for %s"},
        {"TEXT_EAWR_NET_LOST_CONNECTION", "%s lost connection (%s ago)"}, {"TEXT_EAWR_NET_NOT_RESPONDING", "%s is not responding (%s ago)"},
        {"TEXT_EAWR_NET_TIME_WAITED", "Time waited: %s"}, {"TEXT_EAWR_NET_GAME_CONTINUES", "Game continues in %s"},
        {"TEXT_EAWR_NET_KEEPING_OPEN", "Keeping the seat open: agreeing with the other players..."}};
    const auto words = hud::lan_disconnect_words([&](const std::string_view key) {
        const auto at = table.find(key);
        return at != table.end() ? at->second : std::string();
    });
    expect(words.quit == "TEXT_EAWR_NET_QUIT", "a word the table lacks shows as its key");
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::waiting_for_peer;
    view.disconnect.peers = {{1, false, false, 0}, {2, true, false, 2999}};
    view.disconnect.waited_ms = 2999;
    hud::LanDisconnectModel model;
    expect(!model.update(view, players, words, 10'000).shown, "no popup at 2999 ms");
    view.disconnect.waited_ms = 3000;
    expect(!model.update(view, players, words, 10'001).shown, "no popup at exactly 3000 ms: strictly more");
    view.disconnect.waited_ms = 3001;
    auto dialog = model.update(view, players, words, 10'002);
    expect(dialog.shown && dialog.title == "Waiting for Tarkin" && dialog.detail.empty() && dialog.countdown.empty(),
        "the popup names the waited player at 3001 ms; a stalled player is not called dropped");
    expect(dialog.timing == "Time waited: 3 s" && !dialog.keep_open_shown && !dialog.quit_enabled, "time waited, Quit greyed");
    expect(dialog.players.size() == 2 && dialog.players[0].name == "Piett" && dialog.players[0].bar == 1.0 && !dialog.players[0].waited
        && dialog.players[1].waited && dialog.players[1].bar > 0.79 && dialog.players[1].bar < 0.81, "every remote player has a bar");
    view.disconnect.waited_ms = 6002;
    expect(!model.update(view, players, words, 13'002).quit_enabled, "buttons stay greyed at exactly 3000 ms after the dialog opened");
    expect(model.update(view, players, words, 13'003).quit_enabled, "buttons work after 3000 ms");
    // The turns arrive: the dialog closes by itself, and the next one greys its buttons again.
    auto running = view; running.disconnect = {}; running.phase = lan::GalacticLanPhase::running;
    expect(!model.update(running, players, words, 14'000).shown, "turns close the dialog");
    expect(!model.update(view, players, words, 15'000).quit_enabled, "a new dialog has its own button delay");
    // Dropped: the link is lost, the countdown runs and Keep open is offered.
    view.disconnect.peers = {{1, false, false, 0}, {2, true, true, 20'000, 5'000}};
    view.disconnect.waited_ms = 20'000; view.disconnect.remaining_ms = 55'000;
    view.disconnect.can_keep_open = true;
    dialog = model.update(view, players, words, 16'000);
    expect(dialog.detail == "Tarkin lost connection (5 s ago)" && dialog.countdown == "Game continues in 55 s" && dialog.players[1].bar == 0.0,
        "who dropped, how long ago and the countdown");
    expect(dialog.keep_open_shown && !dialog.keep_open_enabled, "Keep the seat open is greyed with the other buttons");
    dialog = model.update(view, players, words, 18'001);
    expect(dialog.keep_open_enabled && dialog.quit_enabled, "then it works");
    view.disconnect.remaining_ms = 1;
    expect(model.update(view, players, words, 18'002).countdown == "Game continues in 1 s", "a started second counts");
    view.disconnect.keeping_open = true; view.disconnect.can_keep_open = false;
    dialog = model.update(view, players, words, 18'003);
    expect(dialog.countdown.find("Keeping the seat open") == 0 && dialog.keep_open_shown && !dialog.keep_open_enabled,
        "the choice shows at once and cannot be made twice");
    // Silent for 30 s with the link still open.
    view.disconnect.keeping_open = false; view.disconnect.remaining_ms.reset();
    view.disconnect.peers = {{2, true, false, 30'000}};
    expect(model.update(view, players, words, 18'004).detail == "Tarkin is not responding (30 s ago)", "not responding");
    // #8954: the same rule tells the save dialog that a player is missing, so it does not cover this dialog.
    expect(hud::lan_player_missing(view), "a silent player is missing");
    auto facts = view;
    facts.disconnect.peers = {{2, true, false, 29'999}};
    expect(!hud::lan_player_missing(facts), "a player who stalls is not");
    facts.disconnect.peers = {{1, false, false, 0}, {2, true, true, 0, 0}};
    expect(hud::lan_player_missing(facts), "a lost link counts at once");
    facts.phase = lan::GalacticLanPhase::ended;
    expect(!hud::lan_player_missing(facts), "an ended match waits for nobody");
    // The player who lost their own connection has their own screen.
    view.rejoin.offered = true;
    expect(!model.update(view, players, words, 18'005).shown, "no waiting dialog beside the player's own screen");
    view.rejoin.offered = false; view.phase = lan::GalacticLanPhase::ended;
    expect(!model.update(view, players, words, 18'006).shown, "none after the match ended");
    // The dialog's chat: the newest player lines, oldest first.
    eawr::net::ChatSnapshot chat;
    chat.seats = {{"Leia", 0}, {"Piett", 1}};
    for (std::uint64_t index = 0; index < 4; ++index) {
        eawr::net::ChatLine line; line.sequence = index + 1; line.sender = static_cast<eawr::net::PeerIndex>(index % 2);
        line.text = "line " + std::to_string(index); chat.lines.push_back(line);
    }
    eawr::net::ChatLine system; system.system = true; chat.lines.push_back(system);
    expect(hud::lan_disconnect_chat(chat, 2, "Player") == "Leia: line 2\nPiett: line 3", "the newest lines");
}

// Hot join C5: the host's question about a new person, the lines about their way in, and the names afterwards.
void somebody_wants_to_join() {
    namespace lan = eawr::presentation::godot_backend;
    namespace hud = eawr::viewer::galactic;
    hud::LanDoorModel model;
    model.words = hud::lan_door_words([](const std::string_view key) -> std::string {
        if (key == "TEXT_EAWR_JOIN_ASKS") return "%s wants to play %s";
        if (key == "TEXT_EAWR_JOIN_PLAYED") return "%s played %s.";
        if (key == "TEXT_EAWR_JOIN_WAS_REMOVED") return "%s was removed.";
        if (key == "TEXT_EAWR_JOIN_TIME") return "Refused in %s";
        if (key == "TEXT_EAWR_JOIN_JOINED") return "%s joined";
        if (key == "TEXT_EAWR_JOIN_LOADING") return "%s loads";
        if (key == "TEXT_EAWR_JOIN_RETURNING") return "%s gets the game";
        if (key == "TEXT_EAWR_JOIN_BATTLE") return "%s waits for the battle";
        if (key == "TEXT_EAWR_JOIN_REFUSE") return "Refuse";
        if (key == "TEXT_EAWR_JOIN_FAILED") return "%s failed: %s";
        return {};
    });
    expect(model.words.accept == "TEXT_EAWR_JOIN_ACCEPT", "a missing word shows its key");
    lan::GalacticLanView view;
    view.phase = lan::GalacticLanPhase::running;
    std::vector<hud::LanDoorSeat> seats{{{1}, "Rebels", "Leia", 1, false}, {{2}, "Empire", "Piett", 2, true}, {{3}, "Zann", "Tyber", 3, true}};
    std::optional<lan::GalacticSeatDoor::Request> request;
    expect(!model.dialog(request, view, seats).shown, "nobody asks");
    request = lan::GalacticSeatDoor::Request{"Nova", 7, 38'001, false, 2};
    auto dialog = model.dialog(request, view, seats);
    expect(dialog.shown && dialog.number == 7 && dialog.title == "Nova wants to play Empire" && dialog.detail.empty() && dialog.timing == "Refused in 39 s", "the person chose; the host says yes or no");
    request->faction = 9;
    expect(model.dialog(request, view, seats).title == "Nova wants to play faction 9", "a faction without a seat in the list still has a name");
    request->faction = 2;
    // The name of a player the host removed, then of one whose seat somebody else has now.
    view.removed_by_host = {{3}}; request->name = "Tyber";
    expect(model.dialog(request, view, seats).detail == "Tyber played Zann.\nTyber was removed.", "the host reads what the name stood for");
    view.removed_by_host.clear();
    std::vector<hud::LanPlayer> players{{0, {1}, "Leia", "REBEL", "", 1}, {1, {2}, "Piett", "EMPIRE", "", 2}, {2, {3}, "Tyber", "UNDERWORLD", "", 3}};
    view.newcomers = {{{3}, "Nova", 4}}; view.newcomers_joined = 1;
    expect(model.take_newcomers(players, view) && players[2].player == "Nova" && !model.take_newcomers(players, view), "the new name, once");
    seats[2].player = "Nova";
    expect(model.dialog(request, view, seats).detail == "Tyber played Zann.\nTyber was removed.", "it still does after the seat has a new player");
    // Beside a player who is there: a place of its own in the list, and a player of its own afterwards.
    auto beside = view;
    beside.newcomers.push_back({{6}, "Lando", 0, 3, 1});
    expect(model.take_newcomers(players, beside) && players.size() == 4 && players[3].peer == 3 && players[3].player == "Lando" && players[3].faction == "REBEL"
        && players[0].departure_control == players[3].departure_control && !players[0].departure_control.empty() && players[1].departure_control.empty()
        && !model.take_newcomers(players, beside), "a player on a new seat is added once, and shares the faction");
    // Hot join A4: a faction the computer plays, after the ones with players.
    auto computers = view;
    auto with_computer = seats; with_computer.push_back({{8}, "Hutts", "Computer", 4, false, true});
    request->name = "Computer"; request->faction = 4;
    dialog = model.dialog(request, computers, with_computer);
    expect(dialog.title == "Computer wants to play Hutts" && dialog.detail.empty(), "the computer's faction has its name, and the computer is not a name somebody had here");
    request->name = "Tyber";
    const std::vector<hud::LanFaction> factions{{4, "HUTTS", "nobody plays the faction"}};
    auto alone = players;
    computers.newcomers = {{{7}, "Jabba", 0, 4, 4}};
    expect(model.take_newcomers(alone, computers, factions) && alone.back().faction == "HUTTS" && alone.back().departure_control == "nobody plays the faction",
        "a player on the computer's faction has its name, and nobody to share it with");
    request->answering = true;
    expect(!model.dialog(request, view, seats).shown, "the question closes with the answer");
    // The notices.
    expect(model.notice(view, 1000) == "Nova joined" && model.notice(view, 1000 + hud::LanDoorModel::notice_ms).empty(), "who joined, for a moment");
    view.entry = {lan::GalacticLanEntryStage::loading, {2}, "Orion", {}, 0}; view.entries = {view.entry};
    expect(model.notice(view, 9000) == "Orion loads", "how far somebody is");
    using Stage = lan::GalacticLanEntryStage;
    for (const auto stage : {Stage::asking, Stage::confirming, Stage::connecting, Stage::loading, Stage::returning}) {
        view.entries.front().stage = stage;
        expect(model.waiting(view) == std::vector<hud::LanDoorWaiting>{{{2}, "Orion", "Refuse (Orion)"}}, "the host may refuse them at every stage of the way in");
        expect(model.waiting(view, true).size() == (stage == Stage::returning ? 1U : 0U), "beside the disconnect dialog only somebody the match may stand still for");
    }
    for (const auto stage : {Stage::none, Stage::joined, Stage::failed}) { view.entries.front().stage = stage; expect(model.waiting(view).empty(), "nothing to take back before or after it"); }
    view.entry.stage = lan::GalacticLanEntryStage::waiting_battle; view.entries = {view.entry};
    expect(model.notice(view, 9001) == "Orion waits for the battle", "nobody comes in during a battle");
    expect(model.waiting(view) == std::vector<hud::LanDoorWaiting>{{{2}, "Orion", "Refuse (Orion)"}}, "and the host may still refuse them");
    view.entries.insert(view.entries.begin(), {lan::GalacticLanEntryStage::waiting_battle, {3}, "Vega", {}, 0});
    expect(model.notice(view, 9001) == "Vega waits for the battle\nOrion waits for the battle", "each who waits is named, not only the latest");
    expect(model.waiting(view) == std::vector<hud::LanDoorWaiting>{{{3}, "Vega", "Refuse (Vega)"}, {{2}, "Orion", "Refuse (Orion)"}}, "and each has a Refuse of their own seat");
    view.entries.front().stage = Stage::returning;
    expect(model.notice(view, 9001) == "Vega gets the game\nOrion waits for the battle", "also one who is further than the other");
    view.entries.front().stage = lan::GalacticLanEntryStage::failed;
    expect(model.waiting(view) == std::vector<hud::LanDoorWaiting>{{{2}, "Orion", "Refuse (Orion)"}}, "one who is refused leaves the other's button");
    view.entry.stage = lan::GalacticLanEntryStage::failed; view.entry.refusal = "no_link";
    expect(model.notice(view, 9002) == "Orion failed: no connection" && model.notice(view, 9002 + hud::LanDoorModel::failed_notice_ms).empty(), "why it failed, for a moment");
    // The new person's own screen: the steps of a return, in the words of somebody who was never here.
    lan::GalacticLanView own;
    own.entering = true; own.phase = lan::GalacticLanPhase::connecting;
    auto screen = hud::lan_rejoin_screen(own, players, false);
    expect(screen.shown && screen.quit && !screen.button && !screen.alone && screen.title == "Joining the game", "on the way in, with a way out");
    own.rejoin.stage = lan::GalacticLanRejoinStage::receiving; own.rejoin.received_bytes = 512; own.rejoin.total_bytes = 1024; own.rejoin.can_continue_alone = true;
    screen = hud::lan_rejoin_screen(own, players, false);
    expect(screen.title == "Joining the game" && screen.progress == 0.5 && !screen.alone, "how much of the game is here");
    own.recovery_refusal = "battle_running";
    expect(hud::lan_rejoin_screen(own, players, false).detail == "The players are in a battle. You join when it is over.", "the battle comes first");
    hud::LanNoticeModel news;
    own.departed = {{2}, {3}};
    const auto coming = news.notice(own, players, 1000);
    expect(coming.find("left") == std::string::npos && coming.find("control") == std::string::npos, "on the way in nobody has left, the own seat least of all");
    own.entering = false; own.phase = lan::GalacticLanPhase::running; own.recovery_refusal.clear(); own.departed = {{2}};
    expect(news.notice(own, players, 1100).find("left") == std::string::npos, "nor does it hear afterwards who left before");
    own.departed = {{2}, {1}};
    expect(news.notice(own, players, 1200).find("left") != std::string::npos, "who leaves from then on is news");
    for (unsigned code = 1; code < static_cast<unsigned>(eawr::net::GalacticSeatRefusal::count); ++code) {
        const auto refusal = static_cast<eawr::net::GalacticSeatRefusal>(code);
        if (refusal != eawr::net::GalacticSeatRefusal::invalid)
            expect(hud::lan_entry_failure_line(std::string(eawr::net::galactic_seat_refusal_reason(refusal))) != "an unknown problem", "every reason has its words");
    }
}

// The new person's own choice, before the host is asked.
void faction_choice_words() {
    namespace hud = eawr::viewer::galactic;
    using Kind = eawr::net::SeatOfferKind;
    const auto words = hud::seat_offer_words([](const std::string_view key) -> std::string {
        if (key == "TEXT_EAWR_JOIN_PICK_FREE") return "%s (left)";
        if (key == "TEXT_EAWR_JOIN_PICK_BESIDE") return "%s (shared)";
        if (key == "TEXT_EAWR_JOIN_PICK_COMPUTER") return "%s (computer)";
        return {};
    });
    expect(words.choose == "TEXT_EAWR_JOIN_PICK" && words.taken == "TEXT_EAWR_JOIN_PICK_TAKEN", "a missing word shows its key");
    expect(hud::seat_offer_caption(words, Kind::free_seat, "Empire") == "Empire (left)" && hud::seat_offer_caption(words, Kind::beside_players, "Rebels") == "Rebels (shared)"
        && hud::seat_offer_caption(words, Kind::computer, "Hutts") == "Hutts (computer)", "each faction says who plays it now");
}

int main() {
    try { somebody_wants_to_join(); faction_choice_words(); rejoin_screen(); notices(); refusal_releases_its_own_request(); departure_notice_expires(); transient_clock_notices(); clock_policy(); waiting_threshold(); shared_speed(); fixed_pace_storage(); cached_pause_notice(); battle_speed_notice(); players_list(); players_list_grouping(); disconnect_dialog(); host_removal(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
