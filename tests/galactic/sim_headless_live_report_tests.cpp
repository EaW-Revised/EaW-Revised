#include "galactic_support.hpp"
#include "../../apps/sim_headless/calibration_result.hpp"
#include "../../apps/sim_headless/cli_galactic_install_report.hpp"
#include "../../apps/sim_headless/cli_memory_checkpoint.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using galactic_test::expect;
using sim_headless::cli::InstalledCampaignReport;
using sim_headless::cli::LiveScriptFaults;
using eawr::platform::LiveGameSession;

void calibration_losses() {
    using namespace sim_headless::calibration;
    std::vector<Slot> fleet{{1, 120, false}, {1, 80, true}, {2, 60, true}, {2, 40, false}};
    auto result = tally(fleet);
    expect(result.winner == 0 && result.lost[0] == 120 && result.lost[1] == 40
        && result.survivors[0] == std::vector<std::size_t>{1}
        && result.survivors[1] == std::vector<std::size_t>{0},
        "a timeout keeps both sides' losses and side-local survivor indices");
    fleet[2].alive = false;
    result = tally(fleet);
    expect(result.winner == 1 && result.lost[1] == 100, "elimination counts all destroyed value");
    fleet[1].alive = false;
    expect(tally(fleet).winner == 0, "mutual destruction has no winner");
}

void live_failure_report(const std::filesystem::path& report_path) {
    std::map<std::string, std::size_t> script_faults;
    LiveGameSession::Options options;
    options.pacing = LiveGameSession::Pacing::driven;
    options.command_source = [&](std::uint64_t) -> std::vector<eawr::sim::galactic::GameCommand> {
        // Collected before the thread fails; the report must retain it after joining.
        script_faults["fixture.script: story script \"warning\""] = 2;
        throw std::runtime_error("controlled \"thread\" failure");
    };
    auto started = LiveGameSession::start(eawr::sim::galactic::synthetic_galaxy({.planets = 4}), options);
    expect(static_cast<bool>(started), "CLI report fixture starts a real live session");
    if (!started) return;
    auto& live = *started.value();
    live.advance_to(1);
    const bool reached = live.wait_for(1, std::chrono::seconds(5));
    live.stop();
    const auto failure = live.failure();
    expect(!reached && live.completed_tick() == 0 && failure
        && failure->code == "EAWR-SIM-0508", "live thread stores its diagnostic without completing tick one");
    if (!failure) return;

    std::ostringstream output;
    InstalledCampaignReport report(output);
    report.story_scripts(script_faults);
    report.live_failure(failure, reached, false, 1, live.completed_tick());
    expect(report.write(report_path.string()), "failed live run writes its JSON report");
    const auto text = output.str();
    expect(text.find("[FAIL] live-run: the live session failed before tick 1 (at 0)") != std::string::npos
        && text.find("EAWR-SIM-0508") != std::string::npos
        && text.find("controlled \"thread\" failure") != std::string::npos,
        "CLI text forwards the real failure code, message and progress");
    expect(text.find("story script \"warning\" (x2)") != std::string::npos,
        "CLI text preserves collected script faults on failure");
    std::ifstream input(report_path, std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    expect(json.find("\"stage\": \"live-run\", \"ok\": false") != std::string::npos
        && json.find("EAWR-SIM-0508") != std::string::npos
        && json.find("controlled \\\"thread\\\" failure") != std::string::npos,
        "CLI JSON preserves and escapes the failure diagnostic");
    expect(json.find("\"story_script_faults\": [") != std::string::npos
        && json.find("story script \\\"warning\\\" (x2)") != std::string::npos,
        "CLI JSON retains script fault details and counts with the failed stage");
}

void other_stops() {
    std::ostringstream timeout, ended, missing;
    InstalledCampaignReport(timeout).live_failure({}, false, true, 10, 3);
    InstalledCampaignReport(ended).live_failure({}, false, false, 10, 3);
    InstalledCampaignReport(missing).live_failure({}, true, false, 10, 10);
    expect(timeout.str().find("timed out waiting for live session tick 10 (at 3)") != std::string::npos,
        "timeout identifies its own reason and progress");
    expect(ended.str().find("the live session ended before tick 10 (at 3)") != std::string::npos
        && ended.str().find("timed out") == std::string::npos,
        "a session end is distinct from a timeout");
    expect(missing.str().find("without a published snapshot") != std::string::npos,
        "a missing publication is distinct from failure, timeout and end");
    eawr::core::Diagnostic failure;
    failure.code = "fixture.failure";
    failure.message = "failure takes precedence";
    std::ostringstream failed_at_deadline;
    InstalledCampaignReport(failed_at_deadline).live_failure(failure, false, true, 10, 3);
    expect(failed_at_deadline.str().find("fixture.failure") != std::string::npos
        && failed_at_deadline.str().find("timed out") == std::string::npos,
        "a stored failure remains visible when the wait also reaches its deadline");
    // #6902: a wait no headless run can answer is named in the report, not a bare timeout.
    std::ostringstream awaited;
    InstalledCampaignReport(awaited).live_failure({}, false, false, 10, 3, "awaiting_input kind=galaxy_paused conflict=0 planet=0");
    expect(awaited.str().find("no headless run can give before tick 10 (at 3): awaiting_input kind=galaxy_paused") != std::string::npos
        && awaited.str().find("timed out") == std::string::npos,
        "an unanswerable wait is named in the report");
}

void victory_report(const std::filesystem::path& report_path) {
    namespace gc = eawr::sim::galactic;
    std::ostringstream output;
    InstalledCampaignReport report(output);
    report.victory("absent", 0, {});
    std::optional<gc::VictoryState> monitor{std::in_place};
    report.victory("active", 60, monitor);
    monitor->context.players.push_back({.player = 2, .faction = "Other\"Side"});
    gc::GalacticVictoryCondition pending{};
    pending.kind = gc::VictoryKind::no_enemy_planets;
    pending.player = 2;
    monitor->pending = pending;
    monitor->remaining = 30;
    report.victory("held", 120, monitor);
    monitor->remaining = 0;
    monitor->waits = 1;
    report.victory("waiting", 150, monitor);
    monitor->waits = 0;
    report.victory("mature", 180, monitor);
    expect(report.write(report_path.string()), "victory report writes JSON");
    std::ifstream input(report_path, std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    expect(output.str().find("no victory monitor") != std::string::npos
        && output.str().find("no pending victory") != std::string::npos,
        "report distinguishes a missing monitor from an active campaign");
    expect(output.str().find("no_enemy_planets, winner 2") != std::string::npos
        && output.str().find("result available") != std::string::npos,
        "report names the actual winning rule and player");
    expect(json.find("\"held\": {\"tick\":120,\"installed\":true,\"pending\":true,\"kind\":\"no_enemy_planets\",\"winner\":2,\"faction\":\"Other\\\"Side\",\"remaining\":30,\"waits\":0,\"mature\":false}") != std::string::npos
        && json.find("\"waits\":1,\"mature\":false") != std::string::npos
        && json.find("\"waits\":0,\"mature\":true") != std::string::npos,
        "JSON retains the rule, escaped faction and delay/wait admission gates");
}
// #10120: an object script's fault reaches the report beside the story scripts', counted rather than repeated.
void object_script_faults(const std::filesystem::path& report_path) {
    eawr::core::Diagnostic object;
    object.code = "EAWR-SCRIPT-0201";
    object.message = "object script: ObjectScript_Fixture (Fixture_Type): boom (6 instances, first object #7 tick 2)";
    auto later = object;
    later.message = "object script: ObjectScript_Fixture (Fixture_Type): boom (object #9 tick 40)";
    eawr::core::Diagnostic story;
    story.code = "EAWR-SCRIPT-0201";
    story.message = "story script Plot at tick 3: broken";
    LiveScriptFaults faults;
    faults.add(std::vector{object, story});
    faults.add(std::vector{later});
    expect(faults.object.size() == 1 && faults.object.begin()->second == 7, "object faults group across steps");
    expect(faults.story.size() == 1 && faults.story.begin()->first == "EAWR-SCRIPT-0201: story script Plot: broken",
        "story faults stay their own source");
    std::ostringstream output;
    InstalledCampaignReport report(output);
    report.story_scripts(faults.story);
    report.object_scripts(faults.object);
    expect(report.write(report_path.string()), "script fault report writes JSON");
    std::ifstream input(report_path, std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    expect(json.find("\"object_script_faults\": [") != std::string::npos
        && json.find("ObjectScript_Fixture (Fixture_Type): boom (x7)") != std::string::npos,
        "the object-script fault appears in the live report with its count");
    expect(output.str().find("1 distinct object script faults") != std::string::npos
        && output.str().find("1 distinct sub-plot script faults") != std::string::npos,
        "both sources are reported apart");
}
// #8426: a sampler that never answers ends the run with a line that names the tick and the way out; one that does lets it go on.
void memory_sampler_release(const std::filesystem::path& report_path) {
    const auto directory = report_path.parent_path() / "sim-headless-memory-release";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    using std::chrono::milliseconds;
    { std::ofstream other(directory / "600.release"); }
    const auto missing = sim_headless::cli::await_memory_release(directory, 1800, milliseconds(20), milliseconds(1));
    expect(missing && missing->find("never released tick 1800") != std::string::npos
        && missing->find("unset EAWR_GC_MEMORY_DIR") != std::string::npos,
        "a missing release names its tick and how to run without a sampler");
    std::ostringstream output;
    InstalledCampaignReport(output).note("memory-sampler", false, missing.value_or(""));
    expect(output.str().starts_with("[FAIL] memory-sampler: the memory sampler never released tick 1800"),
        "the run's own output shows why it ended");
    expect(!sim_headless::cli::await_memory_release(directory, 600, milliseconds(0), milliseconds(1)),
        "a released tick goes on, even with no time left");
    std::filesystem::remove_all(directory);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    calibration_losses();
    live_failure_report(argv[1]);
    other_stops();
    victory_report(argv[1]);
    object_script_faults(argv[1]);
    memory_sampler_release(argv[1]);
    return galactic_test::failures ? 1 : 0;
}
