// #10000: the reinforcement placement preview keeps its last real verdict while the simulation cannot answer.
#include "eawr/presentation/ui/placement_verdict.hpp"
#include "eawr/presentation/ui/reinforcement_release.hpp"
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

void wheel_facing_during_placement() {
    using sim::math::Fixed;
    constexpr auto owner = Fixed::from_raw(350 * Fixed::scale + Fixed::scale / 2);
    constexpr auto up = Fixed::from_raw(15 * Fixed::scale);
    constexpr auto down = Fixed::from_raw(-up.raw());
    std::optional<Fixed> facing;
    std::optional<std::uint64_t> checked = 7;
    for (const auto step : {up, down}) {
        expect(!ui::rotate_placement(true, facing.value_or(owner), step, facing, checked),
            "LC-42: neither wheel direction turns the company");
        expect(!facing && facing.value_or(owner) == owner && checked == 7,
            "land keeps the owner's fractional yaw, no command override and the checked verdict");
    }
    expect(ui::rotate_placement(false, facing.value_or(owner), up, facing, checked)
            && facing == Fixed::from_raw(5 * Fixed::scale + Fixed::scale / 2) && !checked,
        "WR-X01: space wraps past a turn and asks for a fresh verdict");
    checked = 8;
    expect(ui::rotate_placement(false, facing.value_or(owner), down, facing, checked)
            && facing == owner && !checked,
        "WR-X01: reversing from the chosen yaw retains an explicit override at the original angle");
}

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

// #10048: no point on the placement plane is the no-point state, not the last point's verdict.
void off_plane_pointer_drops_the_verdict() {
    Preview preview;
    preview.frame(7, 100, 10, true);
    expect(!preview.frame(7, std::nullopt, 10, true), "off the plane there is nothing to ask");
    expect(preview.asks == 1, "the simulation is not asked");
    expect(preview.verdict.verdict() == std::nullopt, "off the plane no verdict is held");
    expect(preview.cursor() == denied, "never a landing pointer with no plane point, even where the point reads passable");
    expect(preview.frame(7, 101, 10, std::nullopt), "back on the plane the new point is asked");
    expect(preview.cursor() == denied, "and the ALLOWED from before the pointer left is not shown while it has no answer");
    preview.frame(7, 101, 10, true);
    expect(preview.cursor() == ok, "the answer draws");
    preview.frame(7, std::nullopt, 10, std::nullopt);
    expect(preview.frame(7, 101, 10, true), "the same point and tick after an off-plane frame is asked again");
    expect(preview.cursor() == ok, "and answers");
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

void cancelled_or_replaced_company_is_absent_before_composition() {
    Preview preview;
    const auto before_draw = [&](std::optional<int> placing) {
        ui::discard_stale_placement(preview.type, placing, [&] {
            preview.frame(placing, std::nullopt, 10, std::nullopt);
        });
    };
    preview.frame(7, 100, 10, true);
    before_draw(7);
    expect(preview.type == 7 && preview.point == 100 && preview.verdict.valid(), "an uninterrupted drag keeps its pose");
    before_draw(std::nullopt);
    expect(!preview.type && !preview.point && !preview.verdict.verdict(), "cancel clears the pose before drawing");
    preview.frame(7, 100, 10, true);
    before_draw(8);
    expect(preview.type == 8 && !preview.point && !preview.verdict.verdict(), "a switch keeps only the new type");
    expect(preview.asks == 2, "discarding stale poses never queries placement");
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

// #10190, WR-93 to WR-95: a release over the HUD never reaches the battle behind it.
void release_over_the_hud_deploys_nothing() {
    expect(ui::reinforcement_drop(ui::DropSurface::world) == ui::DropOutcome::deploy, "a release over the battle deploys");
    expect(ui::reinforcement_drop(ui::DropSurface::pool_control) == ui::DropOutcome::cancel,
        "a release on the reinforcements button, close button or a slot gives the unit back");
    expect(ui::reinforcement_drop(ui::DropSurface::hud) == ui::DropOutcome::hold,
        "a release on any other HUD part asks nothing and keeps the unit on the pointer");
    for (const bool accepted : {false, true})
        expect(ui::held_gesture(ui::HeldGesture::left_press, accepted) == ui::DropOutcome::cancel,
            "a left press on the battle gives a held unit back");
    expect(ui::held_gesture(ui::HeldGesture::right_release, true) == ui::DropOutcome::deploy, "a right click deploys it");
    expect(ui::held_gesture(ui::HeldGesture::right_release, false) == ui::DropOutcome::hold, "a refused point keeps it");
}

// #10236, WR-96: a right click during the held pool drag acts over the battle only.
void right_click_during_the_drag() {
    expect(ui::right_click_reaches_battle(ui::DropSurface::world), "over the battle the right click asks for arrival");
    for (const auto surface : {ui::DropSurface::pool_control, ui::DropSurface::hud})
        expect(!ui::right_click_reaches_battle(surface), "a HUD part keeps the right click");
}

// CU-13: the pool drag shows the closed hand over the battle and the HUD; a unit left on the pointer does not.
void hud_pointer_during_and_after_the_drag() {
    ui::CursorInput input;
    input.passable = true;
    input.placing = true;
    input.placement_valid = true;
    input.hud = true;
    input.grabbing = true;
    expect(ui::battle_cursor(input) == "POINTER_GRABBING", "the drag over the HUD");
    input.hud = false;
    for (const bool valid : {true, false}) {
        input.placement_valid = valid;
        expect(ui::battle_cursor(input) == "POINTER_GRABBING", "the drag over the battle, valid point or not");
    }
    input.placing = false;
    expect(ui::battle_cursor(input) == "POINTER_GRABBING", "the hand stays until the left button is up");
    input.placing = true;
    input.placement_valid = true;
    input.hud = true;
    input.grabbing = false;
    expect(ui::battle_cursor(input) == "POINTER_NORMAL", "a held unit over the HUD");
    input.hud = false;
    expect(ui::battle_cursor(input) == ok, "a held unit over the battle keeps the landing pointer");
}
} // namespace

int main() {
    wheel_facing_during_placement();
    busy_frames_keep_the_last_verdict(); real_invalid_answer_is_denied(); no_verdict_yet_is_not_allowed();
    off_plane_pointer_drops_the_verdict();
    cancelled_or_replaced_company_is_absent_before_composition();
    retried_every_frame_and_per_tick(); unallowed_asks_nothing(); drop_is_decided_by_the_waiting_query();
    release_over_the_hud_deploys_nothing(); right_click_during_the_drag(); hud_pointer_during_and_after_the_drag();
    return test::ui::failures() ? 1 : 0;
}
