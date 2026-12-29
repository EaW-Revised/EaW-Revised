#pragma once

#include "eawr/core/from_chars.hpp"

#include "eawr/presentation/ui/movie_letterbox.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// HCB-69: LOCK_CONTROLS drops the mouse presses of the galaxy map: the command bar, the map and the radar. Keys are not gated.
// What the original does with the wheel is unread, so wheel turns pass. An open window (a menu, the battle prompt, a network dialog) keeps its
// mouse: a lock must never leave a prompt that nobody can answer. The battle under the map has its own lock.
struct StoryLockGate final {
    bool locked{}, map_showing{}, window_open{};
    [[nodiscard]] constexpr bool active() const noexcept { return locked && map_showing && !window_open; }
    [[nodiscard]] constexpr bool drops_button(const bool pressed, const bool wheel) const noexcept {
        // A release passes: its press was dropped, or came before the lock and must not leave a control held down.
        return active() && pressed && !wheel;
    }
};

// The local HUD state a story plot drives (#236, G9/G10; WST-49, WST-75): which components flash, whether the human's
// controls are locked and whether map scrolling is locked. It only receives the presentation requests the session
// published for this seat (FLASH_GUI, LOCK_CONTROLS, SCROLL_LOCK) and never reaches the simulation: nothing here is
// saved, hashed or replayed, and no state of this class can change a sim result. Nothing knows a component's name; the
// HUD resolves the names it is given against the controls the loaded data authored.
class StoryHudState final {
public:
    // WST-75/144: a FLASH_GUI reward flashes its component for three pulses of 0.5 s; a quiet mission flashes the story
    // button in the same pulses until pressed or stopped by script.
    static constexpr double flash_period_seconds = 0.5;
    static constexpr int flash_pulses = 3;
    // A safety cap, not a rule of the original: a plot cannot grow the list without bound.
    static constexpr std::size_t max_flashes = 64;

    struct Flash {
        std::string component;
        double elapsed{};
        bool until_pressed{};
    };

    // Applies one request published for this seat. Returns false for a request that is not a story HUD one. The flash
    // changes count in the order of the calls: StoryFeedPass makes them in the order of the feed.
    bool apply(const sim::galactic::story::ConsumerRequest& request) {
        using sim::galactic::story::Consumer;
        // WST-145: one forced planet per slot type; "0" clears that type wherever it was.
        if (request.consumer == Consumer::gui && request.reward_name == "SHOW_SPECIAL_SLOT" && request.parameters.size() == 3) {
            if (request.parameters[2] == "0") special_slots_.erase(request.parameters[1]);
            else special_slots_[request.parameters[1]] = request.parameters[0];
            return true;
        }
        if (request.consumer == Consumer::gui && request.reward_name == "GUI_Component_Stop_Flash" && request.parameters.size() == 1) {
            stop_flash(request.parameters.front());
            return true;
        }
        if (request.consumer == Consumer::gui && request.reward_name == "FLASH_GUI" && !request.parameters.empty()) {
            flash(request.parameters.front());
            return true;
        }
        // legacy #6634: Letter_Box_In(seconds) / Letter_Box_Out(seconds) from a story script: the bands slide in or out over
        // the given seconds (0 = at once). The seconds arrive as text the host checked (finite, not negative); a request
        // that is not that is ignored here, never an abort.
        if (request.consumer == Consumer::camera && !request.parameters.empty()
            && (request.reward_name == "LETTER_BOX_IN" || request.reward_name == "LETTER_BOX_OUT")) {
            const auto& text = request.parameters.front();
            double seconds{};
            const auto parsed = eawr::core::from_chars(text.data(), text.data() + text.size(), seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(seconds) || seconds < 0.0) return false;
            letterbox_on_ = request.reward_name == "LETTER_BOX_IN";
            letterbox_seconds_ = seconds;
            if (seconds == 0.0) letterbox_progress_ = letterbox_on_ ? 1.0F : 0.0F; // at once, before the next frame
            return true;
        }
        if (request.consumer == Consumer::control && !request.parameters.empty()) {
            const bool on = request.parameters.front() != "0";
            if (request.reward_name == "LOCK_CONTROLS") {
                lock_started_ = on && (lock_started_ || !controls_locked_);
                controls_locked_ = on;
                return true;
            }
            if (request.reward_name == "SCROLL_LOCK") { scroll_locked_ = on; return true; }
            if (request.reward_name == "ENABLE_FLEET_COMBINE") { fleet_combine_ = on; return true; }
            if (request.reward_name == "LOCK_PLANET_SELECTION") { planet_selection_locked_ = on; return true; }
        }
        return false;
    }

    // WST-75: three pulses; a new request restarts the pulse and makes a flash without an end a finite one.
    void flash(const std::string_view component) {
        const auto same = find_flash(component);
        if (same != flashes_.end()) { same->elapsed = 0.0; same->until_pressed = false; }
        else if (flashes_.size() < max_flashes) flashes_.push_back({std::string(component), 0.0, false});
    }
    // WST-144: flashes the component without an end of its own; a flash already running keeps its phase.
    void flash_until_pressed(const std::string_view component) {
        const auto same = find_flash(component);
        if (same != flashes_.end()) same->until_pressed = true;
        else flashes_.push_back({std::string(component), 0.0, true});
    }
    void stop_flash(const std::string_view component) {
        const auto same = find_flash(component);
        if (same == flashes_.end()) return;
        finished_.push_back(std::move(same->component));
        flashes_.erase(same);
    }

    // A new or loaded session: nothing is locked or flashing. The flashes that were running count as finished, so the HUD
    // puts their controls back.
    void reset() {
        auto finished = std::move(finished_);
        for (auto& flash : flashes_) finished.push_back(std::move(flash.component));
        *this = {};
        finished_ = std::move(finished);
    }

    // Moves every pulse on. A finished flash leaves the list and its component name goes to take_finished, so the HUD can
    // put the control back to its resting look.
    void advance(double seconds) {
        letterbox_progress_ = eawr::presentation::ui::advance_movie_letterbox(letterbox_progress_, letterbox_on(), seconds, letterbox_seconds_);
        const double length = flash_period_seconds * flash_pulses;
        for (auto& flash : flashes_) flash.elapsed += std::max(0.0, seconds);
        for (auto it = flashes_.begin(); it != flashes_.end();) {
            if (!it->until_pressed && it->elapsed >= length) { finished_.push_back(std::move(it->component)); it = flashes_.erase(it); }
            else ++it;
        }
    }

    // How bright the flash art is now: full at the start of each pulse, fading to dark at its end (WST-144).
    [[nodiscard]] double intensity(const Flash& flash) const noexcept {
        return 1.0 - std::fmod(flash.elapsed, flash_period_seconds) / flash_period_seconds;
    }
    [[nodiscard]] const std::vector<Flash>& flashes() const noexcept { return flashes_; }
    [[nodiscard]] std::vector<std::string> take_finished() { return std::exchange(finished_, {}); }
    // Writes the look of every control that changed: write(component, level), no level for the resting look. The finished
    // ones come first, so a control that was stopped and flashes again shows its new flash.
    template <class Write> void draw(Write&& write) {
        for (const auto& name : take_finished()) write(name, std::optional<double>{});
        for (const auto& flash : flashes_) write(flash.component, std::optional<double>{intensity(flash)});
    }

    [[nodiscard]] bool controls_locked() const noexcept { return controls_locked_; }
    [[nodiscard]] bool scroll_locked() const noexcept { return scroll_locked_; }
    // True once after the controls became locked: the drag in progress is dropped then (HCB-69).
    [[nodiscard]] bool take_lock_started() noexcept { return std::exchange(lock_started_, false); }
    // WST-142: whether the human may merge fleets and land a fleet on an own planet (on until a plot switches it off).
    [[nodiscard]] bool fleet_combine() const noexcept { return fleet_combine_; }
    // WST-145: the forced ability slots, slot keyword to planet type name.
    [[nodiscard]] const std::map<std::string, std::string>& special_slots() const noexcept { return special_slots_; }
    // WST-147: whether a plot holds the planet selection (the map input's selection lock).
    [[nodiscard]] bool planet_selection_locked() const noexcept { return planet_selection_locked_; }
    // The letterbox a story script asked for: whether it is on (the target) and how far the bands have slid (0..1).
    // While it is on the game GUI is hidden (HCB-11c); the HUD owns the drawing and the authored band height.
    [[nodiscard]] bool letterbox_on() const noexcept { return letterbox_on_ || tour_on_; }
    // #6291 (GCT-07): the player's cinematic tour asks for the same bands, sliding over half a second, and for the GUI to be
    // hidden; a story script's own request is untouched and keeps them on after the tour ends.
    void set_tour(bool on) noexcept {
        if (tour_on_ == on) return;
        tour_on_ = on;
        if (!letterbox_on_) letterbox_seconds_ = tour_slide_seconds;
    }
    [[nodiscard]] bool tour_on() const noexcept { return tour_on_; }
    static constexpr double tour_slide_seconds = eawr::presentation::ui::movie_letterbox_slide_seconds;
    [[nodiscard]] float letterbox_progress() const noexcept { return letterbox_progress_; }
    [[nodiscard]] bool letterbox_visible() const noexcept { return letterbox_on() || letterbox_progress_ > 0.0F; }

private:
    [[nodiscard]] static bool equal(std::string_view a, std::string_view b) noexcept {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
            return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
    }

    [[nodiscard]] std::vector<Flash>::iterator find_flash(const std::string_view component) {
        return std::find_if(flashes_.begin(), flashes_.end(), [&](const Flash& flash) { return equal(flash.component, component); });
    }

    std::vector<Flash> flashes_;
    std::map<std::string, std::string> special_slots_;
    std::vector<std::string> finished_;
    bool controls_locked_{}, scroll_locked_{}, lock_started_{};
    bool fleet_combine_{true}, planet_selection_locked_{};
    bool letterbox_on_{};
    bool tour_on_{};
    double letterbox_seconds_{};
    float letterbox_progress_{};
};

} // namespace eawr::viewer::galactic
