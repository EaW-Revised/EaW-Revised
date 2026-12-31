#pragma once

#include "story_feed_pass.hpp"

#include "eawr/core/text.hpp"
#include "eawr/platform/live_story_feed.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::viewer::galactic {

// WST-124: which tutorial arrows are up, in ten fixed places. A new arrow takes the first free place; while none is free it is not
// added. No engine types: the HUD draws them, the tests run the same rules.
class TutorialArrowList final {
public:
    enum class Target : std::uint8_t { button, planet, build };
    // The planet controls an arrow can point at (FLASH_PLANET_GUI's region keyword).
    enum class Region : std::uint8_t { planet, fleet, troops };
    struct Arrow {
        Target target{};
        std::string name;   // the button, the planet's location type, or the build choice's object type
        Region region{};
        std::uint8_t fleet{}; // the orbit slot for Region::fleet
        std::string label;  // the name HIDE_TUTORIAL_CURSOR removes it by; empty when the story gave none
        bool keep{};        // a planet arrow the story asked to keep through a battle
        bool in_battle{};   // asked for while this seat was in a battle
        // A kept arrow from a battle is not for the galaxy: it is not drawn there, but it holds its place.
        [[nodiscard]] bool shows_on_galaxy() const noexcept { return !in_battle; }
        friend bool operator==(const Arrow&, const Arrow&) = default;
    };
    static constexpr std::size_t capacity = platform::story_arrow_limit;
    using Places = std::array<std::optional<Arrow>, capacity>;

    // The arrow a request asks for, if any. is_button(name): whether the HUD has a button of that name. A flashed button gets an
    // arrow, a flashed picture or text does not.
    template <class IsButton>
    [[nodiscard]] static std::optional<Arrow> arrow_of(const sim::galactic::story::ConsumerRequest& request, IsButton&& is_button) {
        const auto parameter = [&](const std::size_t slot) { return slot < request.parameters.size() ? request.parameters[slot] : std::string{}; };
        if (request.consumer != sim::galactic::story::Consumer::gui) return std::nullopt;
        if (request.reward_name == "FLASH_GUI") {
            if (!is_button(parameter(0))) return std::nullopt;
            return Arrow{Target::button, parameter(0), {}, {}, parameter(1), false};
        }
        if (request.reward_name == "FLASH_PRODUCTION_CHOICE") return Arrow{Target::build, parameter(0), {}, {}, parameter(1), false};
        if (request.reward_name != "FLASH_PLANET_GUI") return std::nullopt;
        const auto region = parameter(1);
        Arrow arrow{Target::planet, parameter(0), Region::planet, 0, parameter(3), !parameter(4).empty()};
        if (core::iequals(region, "FLASH_TROOPS")) arrow.region = Region::troops;
        else if (core::iequals(region, "FLASH_FLEET")) {
            // One of the three orbit slots; without a valid slot the original shows nothing.
            const auto slot = parameter(2);
            int value = -1;
            const auto [end, error] = std::from_chars(slot.data(), slot.data() + slot.size(), value);
            if (error != std::errc{} || end != slot.data() + slot.size() || value < 0 || value > 2) return std::nullopt;
            arrow.region = Region::fleet;
            arrow.fleet = static_cast<std::uint8_t>(value);
        } else if (region.size() < 6 || !core::iequals(std::string_view(region).substr(0, 6), "FLASH_")) {
            return std::nullopt; // not a region keyword: nothing to point at
        }
        return arrow;
    }

    // One request of the feed pass. True when it is wholly handled here; FLASH_GUI also goes on to the button flash. moved(arrow)
    // hears of a planet arrow that was asked for just now on the galaxy, before it is added: the HUD may move the camera to that
    // planet. A request the display had lost changes the arrows only, so neither its flash nor its camera move comes late.
    template <class IsButton, class Moved>
    bool apply(const StoryFeedPass::Request& request, IsButton&& is_button, Moved&& moved) {
        using Kind = StoryFeedPass::Request::Kind;
        if (request.kind == Kind::arrows_restart) { clear(); return true; }
        const bool lost = request.kind == Kind::lost_arrow;
        if (platform::is_story_battle(request)) { leave_galaxy(); return true; }
        if (request.consumer != sim::galactic::story::Consumer::gui) return lost;
        if (request.reward_name == "HIDE_TUTORIAL_CURSOR") {
            remove(request.parameters.empty() ? std::string{} : request.parameters.front());
            return true;
        }
        if (auto arrow = arrow_of(request, is_button)) {
            arrow->in_battle = request.in_battle;
            if (!lost && !arrow->in_battle && arrow->target == Target::planet) moved(std::as_const(*arrow));
            const auto free = std::find(places_.begin(), places_.end(), std::nullopt);
            if (free != places_.end()) *free = std::move(arrow);
        }
        return lost || request.reward_name == "FLASH_PLANET_GUI" || request.reward_name == "FLASH_PRODUCTION_CHOICE";
    }

    [[nodiscard]] const Places& places() const noexcept { return places_; }
    [[nodiscard]] bool empty() const noexcept {
        return std::none_of(places_.begin(), places_.end(), [](const auto& place) { return place.has_value(); });
    }
    void clear() noexcept { places_.fill(std::nullopt); }

private:
    // The first place whose arrow has the label (an empty label matches an arrow the story gave no label). The others stay where
    // they are.
    void remove(const std::string& label) {
        for (auto& place : places_)
            if (place && place->label == label) { place.reset(); return; }
    }
    // A battle drops every arrow but a kept one.
    void leave_galaxy() {
        for (auto& place : places_) if (place && !place->keep) place.reset();
    }

    Places places_;
};

} // namespace eawr::viewer::galactic
