#pragma once

#include "story_hud_state.hpp"

#include "eawr/platform/live_story_feed.hpp"

#include <cstdint>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::viewer::galactic {

// WST-58/75/144 (#12261): the one reader of the story feed for the summary window and the HUD state. Both see the same
// snapshot, and every flash change (a quiet mission, FLASH_GUI, a build button's flash, a script's stop) is applied at its
// row's place, so no change can overtake another one. No engine types: the tests run the viewer's order.
class StoryFeedPass final {
public:
    // A request as the HUD takes it. One that the feed's window had lost is for the tutorial arrows only (WST-124); before those
    // comes arrows_restart when the feed has forgotten some of them.
    struct Request : sim::galactic::story::ConsumerRequest {
        enum class Kind { live, lost_arrow, arrows_restart };
        Kind kind{Kind::live};
        bool in_battle{}; // this seat was in a battle when the story asked
    };

    // fetch(cursor) reads the feed. started(published) lets the summary rebuild its goals before the first row. quiet(row)
    // hands the row to the summary and tells whether it is a quiet mission that found the window closed at this row.
    // buttons(request) names the controls a request flashes besides FLASH_GUI's own.
    template <class Fetch, class Started, class Quiet, class Buttons>
    void read(StoryHudState& hud, const std::string_view story_button, Fetch&& fetch, Started&& started, Quiet&& quiet,
        Buttons&& buttons) {
        auto published = fetch(cursor_);
        started(std::as_const(published));
        if (published.arrows_cut) requests_.push_back({{}, Request::Kind::arrows_restart});
        for (auto& row : published.lost_arrows)
            requests_.push_back({std::move(std::get<sim::galactic::story::ConsumerRequest>(row.event.payload)), Request::Kind::lost_arrow, row.in_battle});
        for (auto& row : published.events) {
            if (quiet(std::as_const(row))) hud.flash_until_pressed(story_button);
            auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
            if (!request) continue;
            hud.apply(*request);
            for (const auto& name : buttons(std::as_const(*request))) hud.flash(name);
            requests_.push_back({std::move(*request), Request::Kind::live, row.in_battle});
        }
        cursor_ = published.through; // it includes filtered notifications for the other owners
    }

    // The requests read since the last call, in feed order, for the HUD's other work (arrows, camera, messages). A press
    // of the story button reads the feed too, so there can be more than one read between two calls.
    [[nodiscard]] std::vector<Request> take_requests() { return std::exchange(requests_, {}); }

    // A new or loaded session: its feed starts at cursor zero.
    void reset() { *this = {}; }

private:
    std::uint64_t cursor_{};
    std::vector<Request> requests_;
};

} // namespace eawr::viewer::galactic
