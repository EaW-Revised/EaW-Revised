#include "cli_galactic_save_loop.hpp"

#include "save_compare.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sim_headless::cli {
namespace {

namespace gc = eawr::sim::galactic;
using Session = eawr::platform::LiveGameSession;

constexpr auto wait_limit = std::chrono::minutes(10);
// The live run's own sample stride: story speech is answered at its multiples.
constexpr std::uint64_t speech_stride = 60;

[[nodiscard]] std::string at_text(const std::uint64_t tick) { return "tick " + std::to_string(tick); }

// Nothing plays the story's speech here; its lines end as streams that cannot start do (WST-109, WST-121). Answering at
// multiples of the stride gives a loaded game the same orders at the same ticks as the game that wrote the save.
void answer_speech(Session& session) {
    const auto frame = session.frame();
    if (!frame.latest) return;
    const auto speech = session.story_speech();
    const auto battle = session.battle_story_speech();
    for (const auto& seat : frame.latest->seats()) {
        if (seat.kind != gc::SeatKind::human || !seat.active) continue;
        if (speech && !speech->lines.empty())
            session.submit(eawr::platform::LiveGameOrder{seat.seat_id, gc::StorySpeechDone{speech->lines.front().line}, {}});
        if (battle && !battle->queue.lines.empty())
            session.submit(eawr::platform::LiveGameOrder{seat.seat_id,
                gc::StoryBattleSpeechDone{battle->conflict, battle->queue.lines.front().line}, {}});
        return;
    }
}

// What a driven game has answered so far. The original and each loaded game keep their own.
struct Answers {
    eawr::sim::EntityId conflict{};
    eawr::platform::UnattendedBattles battles{};
};

// Drives `session` from tick `from` to `to`, answering what a player would have to: conflict choices, forced battles,
// speech and a story hold of the galaxy. False with the named wait or failure.
[[nodiscard]] bool drive(Session& session, std::uint64_t from, const std::uint64_t to, Answers& answers,
    const eawr::sim::SeatId human, std::string& problem) {
    std::size_t resumed = 0;
    while (from < to) {
        const auto next = std::min(to, (from / speech_stride + 1) * speech_stride);
        const auto advance = [&] {
            return eawr::platform::advance_unattended(session, next, wait_limit, answers.conflict, false,
                std::chrono::seconds(20), &answers.battles);
        };
        auto advanced = advance();
        while (!advanced.reached && !advanced.timed_out && advanced.stalled
               && advanced.stalled->kind == eawr::platform::LiveAwaitedInput::Kind::galaxy_paused && ++resumed < 1000) {
            session.submit(eawr::platform::LiveGameOrder{human, gc::ResumeGalaxy{}, {}});
            advanced = advance();
        }
        if (const auto failure = session.failure()) { problem = eawr::core::format_diagnostic(*failure); return false; }
        if (advanced.battle_over_limit) { problem = "battle over --live-battle-limit before " + at_text(next); return false; }
        if (!advanced.reached) {
            problem = advanced.stalled ? advanced.stalled->describe() : std::string("timed out before ") + at_text(next);
            return false;
        }
        from = next;
        if (from % speech_stride == 0) answer_speech(session);
    }
    return true;
}

struct Saved {
    std::uint64_t bytes{};
    long long save_ms{};
};

// Requests a save at the session's current target and drives one tick so the barrier runs.
[[nodiscard]] bool save(Session& session, const std::string& directory, const std::string& name, const std::uint64_t tick,
    Answers& answers, const eawr::sim::SeatId human, Saved& out, std::string& problem) {
    eawr::platform::LiveSaveRequest request;
    request.seat = human;
    request.name = name;
    const auto began = std::chrono::steady_clock::now();
    const auto token = session.request_save(request);
    if (!drive(session, tick, tick + 1, answers, human, problem)) return false;
    if (!session.wait_save(token, wait_limit)) { problem = "save did not finish"; return false; }
    out.save_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    const auto outcome = session.terminal_save_outcome(token);
    if (!outcome || outcome->phase != eawr::platform::LiveSavePhase::completed) {
        problem = outcome && outcome->diagnostic ? eawr::core::format_diagnostic(*outcome->diagnostic) : "save failed";
        return false;
    }
    std::error_code error;
    out.bytes = std::filesystem::file_size(std::filesystem::path(directory) / (name + ".eawrsave"), error);
    return true;
}

[[nodiscard]] eawr::core::Result<eawr::checkpoint::Checkpoint> read_save(const std::string& directory, const std::string& name) {
    std::ifstream input(std::filesystem::path(directory) / (name + ".eawrsave"), std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    return eawr::checkpoint::parse_checkpoint(bytes, name);
}

// What each player has queued for production, and the battle events so far: says what a save had to hold.
[[nodiscard]] std::string contents(const Session& session) {
    const auto frame = session.frame();
    std::string out = frame.conflict ? "conflict open" : frame.pending_conflict ? "conflict pending" : "no open conflict";
    if (!frame.latest || !frame.latest->production()) return out;
    std::map<gc::PlayerId, std::size_t> queued;
    for (const auto& planet : frame.latest->production()->planets)
        for (const auto& queue : planet.queues) queued[planet.target_owner] += queue.size();
    out += "; queued production by owner:";
    for (const auto& [owner, count] : queued)
        if (count) out += ' ' + std::to_string(owner) + '=' + std::to_string(count);
    return out;
}

[[nodiscard]] std::string battles(const Session& session, std::uint64_t& cursor) {
    const auto events = session.galactic_events_after(cursor);
    cursor = events.through;
    std::size_t count = 0;
    std::string last;
    for (const auto& row : events.events) {
        const auto kind = row.event.kind;
        if (kind != gc::GalacticEventKind::planet_combat_begin && kind != gc::GalacticEventKind::conflict_pending
            && kind != gc::GalacticEventKind::auto_resolve_completed) continue;
        ++count;
        last = std::string(gc::to_string(kind)) + " at " + at_text(row.event.tick);
    }
    return std::to_string(count) + " battle events since the last save" + (count ? ", last " + last : std::string{})
        + (events.incomplete ? " (retention overrun)" : "");
}

} // namespace

bool run_save_loop(const InstalledCampaignRequest& request, InstalledCampaignReport& report, Session& game,
    const Session::Options& live_options, const eawr::sim::SeatId human) {
    const auto& directory = request.save_loop_directory;
    Answers answered{{}, {wait_limit, request.live_battle_limit, {}}};
    std::uint64_t current = 0, event_cursor = 0;
    std::string problem;
    const auto stop = [&](const std::string& stage, const std::string& detail) {
        report.note(stage, false, detail + (problem.empty() ? std::string{} : ": " + problem));
        return false;
    };
    for (auto at = request.save_from; at < request.live_ticks; at += request.save_every) {
        const auto name = "prof-" + std::to_string(at);
        Saved saved;
        if (!drive(game, current, at, answered, human, problem)) return stop("save-loop", "advance refused before " + name);
        if (!save(game, directory, name, at, answered, human, saved, problem)) return stop("save-loop", name);
        current = at + 1;
        const auto began = std::chrono::steady_clock::now();
        auto loaded = game.prepare_load(name, false);
        if (!loaded) {
            problem = eawr::core::format_diagnostic(loaded.error());
            return stop("save-loop-restore", name);
        }
        const auto load_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        const auto hashes = game.tick_hashes();
        const bool equal = !hashes.empty() && loaded.value()->completed_tick() == current
            && loaded.value()->state_sha256() == hashes.back();
        report.note("save-loop", equal, name + " tick=" + std::to_string(current) + " restored=" + loaded.value()->state_sha256()
            + " bytes=" + std::to_string(saved.bytes) + " save_ms=" + std::to_string(saved.save_ms)
            + " load_ms=" + std::to_string(load_ms));
        if (!equal) return false;
        report.note("save-contents", true, name + ": " + contents(game) + "; " + battles(game, event_cursor));
        if (!request.save_continue) continue;

        // A loaded save has to play on like the game that wrote it, not only restore to the same state.
        const auto end = current + request.save_continue;
        auto options = live_options;
        if (request.save_continue_workers) options.workers = request.save_continue_workers;
        auto resumed = Session::start(std::move(loaded).value(), options);
        if (!resumed) {
            problem = eawr::core::format_diagnostic(resumed.error());
            return stop("save-continue-start", name);
        }
        auto conflict = answered; // what the loaded game starts from, before the original answers further conflicts
        if (!drive(game, current, end, answered, human, problem)) return stop("save-continue", "original after " + name);
        const auto original = game.tick_hashes();
        if (!drive(*resumed.value(), current, end, conflict, human, problem))
            return stop("save-continue", "loaded game of " + name);
        const auto differs = first_hash_difference(original, resumed.value()->tick_hashes(), end, request.save_continue);
        report.note("save-continue", !differs, name + " workers=" + std::to_string(live_options.workers) + "/"
            + std::to_string(options.workers) + " ticks=" + std::to_string(request.save_continue)
            + (differs ? " first_difference_tick=" + std::to_string(*differs) : " equal")
            + "; loaded game: " + contents(*resumed.value()));
        if (differs) return false;

        // The state that is saved but not hashed: both games save once more and every section has to match.
        const auto first = "end-original-" + std::to_string(at), second = "end-loaded-" + std::to_string(at);
        if (!save(game, directory, first, end, answered, human, saved, problem)) return stop("save-continue", first);
        if (!save(*resumed.value(), directory, second, end, conflict, human, saved, problem))
            return stop("save-continue", second);
        current = end + 1;
        const auto a = read_save(directory, first), b = read_save(directory, second);
        if (!a || !b) {
            problem = eawr::core::format_diagnostic(a ? b.error() : a.error());
            return stop("save-continue", "unreadable end save of " + name);
        }
        const auto sections = differing_sections(a.value(), b.value());
        std::string names;
        for (const auto& section : sections) names += ' ' + section;
        report.note("save-continue-sections", sections.empty(), name + " tick=" + std::to_string(current)
            + " sections=" + std::to_string(a.value().sections.size()) + (names.empty() ? " equal" : " differ:" + names));
        if (!sections.empty()) return false;
    }
    return true;
}

} // namespace sim_headless::cli
