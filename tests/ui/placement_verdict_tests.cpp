// #10000: the reinforcement placement preview keeps its last real verdict while the simulation cannot answer.
#include "eawr/presentation/ui/placement_verdict.hpp"
#include "ui_test_support.hpp"
#include "eawr/presentation/ui/cursors.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

// What the viewer holds for one preview: the held unit and point, the last real verdict, the tick it answered.
struct Preview {
    ui::PlacementVerdict verdict;
    std::optional<std::uint64_t> checked;
    std::optional<int> type;
    std::optional<int> point;
    int asks = 0;
    // One render frame. `answer` is the simulation's reply for this frame: nullopt = the simulation holds the world.
    bool frame(const std::optional<int> held, const std::optional<int> at, const std::uint64_t tick,
        const std::optional<bool> answer) {
        return ui::placement_frame(verdict, checked, type, point, held, at, true, [&] { return tick; },
            [&]() -> std::optional<bool> { ++asks; return answer; });
    }
    [[nodiscard]] std::string_view cursor() const {
        ui::CursorInput input;
        input.passable = true; // the ground point is on the playable area
        input.placing = true;
        input.placement_valid = verdict.valid();
        return ui::battle_cursor(input);
    }
};
constexpr std::string_view ok = "POINTER_REINFORCEMENTS_LANDING_POINT";
constexpr std::string_view denied = "POINTER_CANT_MOVE";

// The owner's flicker: the point changes every frame (the camera moves during the drag) and the simulation is busy on some
// frames. The drawn state must never read DENIED without a real invalid answer.
void busy_frames_keep_the_last_verdict() {
    Preview preview;
    expect(preview.frame(7, 100, 10, true), "the first frame asks");
    expect(preview.cursor() == ok, "an ALLOWED answer draws the landing pointer");
    for (int step = 1; step <= 6; ++step) {
        const bool busy = step % 2 == 1;
        preview.frame(7, 100 + step, 10, busy ? std::nullopt : std::optional<bool>(true));
        expect(preview.cursor() == ok, "a moved point with no answer keeps ALLOWED, never DENIED");
        expect(preview.verdict.verdict() == std::optional<bool>(true), "the kept state is a real verdict");
    }
    expect(preview.asks == 7, "every moved point asked the simulation again");
}

void real_invalid_answer_is_denied() {
    Preview preview;
    preview.frame(7, 100, 10, true);
    preview.frame(7, 101, 10, false);
    expect(preview.cursor() == denied, "a real invalid answer draws DENIED");
    preview.frame(7, 102, 10, std::nullopt);
    expect(preview.cursor() == denied, "no answer keeps the last real verdict, DENIED too");
    preview.frame(7, 102, 10, true);
    expect(preview.cursor() == ok, "the answer that lands later replaces it");
}

void no_verdict_yet_is_not_allowed() {
    Preview preview;
    preview.frame(7, 100, 10, std::nullopt);
    expect(preview.cursor() == denied, "no verdict exists yet for the held type: false");
    expect(preview.verdict.verdict() == std::nullopt, "nothing was answered");
    preview.frame(7, 100, 10, true);
    expect(preview.cursor() == ok, "the first answer draws");
    preview.frame(8, 100, 10, std::nullopt);
    expect(preview.cursor() == denied, "another held type forgets the verdict of the first");
    preview.frame(std::nullopt, std::nullopt, 10, std::nullopt);
    expect(!preview.verdict.verdict().has_value(), "releasing the unit forgets it");
}

void retried_every_frame_and_per_tick() {
    Preview preview;
    preview.frame(7, 100, 10, true);
    expect(!preview.frame(7, 100, 10, true), "same point, same tick: answered, no second question");
    expect(preview.frame(7, 100, 11, false), "the next tick asks again");
    preview.checked.reset();
    preview.frame(7, 100, 11, std::nullopt);
    expect(preview.frame(7, 100, 11, std::nullopt), "an unanswered frame asks again on the next frame (retry)");
    expect(preview.frame(7, 100, 11, true), "and again until it answers");
    expect(!preview.frame(7, 100, 11, true), "then it rests");
    ui::placement_facing_changed(preview.checked);
    expect(preview.cursor() == ok, "a turned facing keeps the drawn verdict");
    expect(preview.frame(7, 100, 11, false), "and asks again");
    expect(preview.cursor() == denied, "the new facing's answer draws");
}

void unallowed_asks_nothing() {
    ui::PlacementVerdict verdict;
    std::optional<std::uint64_t> checked;
    std::optional<int> type, point;
    bool asked = false;
    const bool queried = ui::placement_frame(verdict, checked, type, point, std::optional<int>(7), std::optional<int>(1),
        false, [&] { asked = true; return std::uint64_t{1}; }, [&]() -> std::optional<bool> { asked = true; return true; });
    expect(!queried && !asked, "a battle that may not reinforce asks nothing (and reads no tick)");
}

// The drop: the preview kept a verdict for a moved point; the one waiting query decides.
void drop_is_decided_by_the_waiting_query() {
    ui::PlacementVerdict verdict;
    verdict.answered(true); // stale ALLOWED kept while the simulation was busy
    bool waited = false;
    expect(!ui::placement_drop(verdict, [&] { waited = true; return false; }), "a stale ALLOWED never places an illegal drop");
    expect(waited, "the drop asks the simulation itself");
    expect(!verdict.valid(), "the authoritative answer is what is drawn");
    verdict.answered(false); // DENIED kept at the previous point
    expect(ui::placement_drop(verdict, [&] { return true; }), "a legal drop is not refused by a kept DENIED (busy at release)");
}
} // namespace

int main() {
    busy_frames_keep_the_last_verdict(); real_invalid_answer_is_denied(); no_verdict_yet_is_not_allowed();
    retried_every_frame_and_per_tick(); unallowed_asks_nothing(); drop_is_decided_by_the_waiting_query();
    return test::ui::failures() ? 1 : 0;
}
