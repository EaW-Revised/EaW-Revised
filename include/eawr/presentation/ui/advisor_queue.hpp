#pragma once

// WGUI-66..68: the battle's advisor text queue. Every line that reaches a battle is urgent (WGUI-115, Game_Message): it goes to
// the front and cuts the delay of the line on screen. Presentation only, wall-clock.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>

namespace eawr::presentation::ui {

class AdvisorQueue final {
public:
    void urgent(std::string text) {
        lines_.push_front(std::move(text));
        delay_ = 0.0;
    }
    // One update: the delay runs down while positive and the popup fades in by 8 alpha; after it the popup fades out by 8,
    // and once it is gone the next line is taken when the popup may be built (`open`, WGUI-68).
    [[nodiscard]] std::optional<std::string> advance(const double seconds, const bool open) {
        delay_ = std::max(0.0, delay_ - std::max(0.0, seconds));
        if (delay_ > 0.0) alpha_ = static_cast<std::uint8_t>(std::min(255, alpha_ + 8));
        else if (alpha_ != 0) alpha_ = static_cast<std::uint8_t>(std::max(0, alpha_ - 8));
        else if (!lines_.empty() && open) {
            auto line = std::move(lines_.front());
            lines_.pop_front();
            return line;
        }
        return std::nullopt;
    }
    // How long the accepted line stays: Advisor_Hint_Duration times its length.
    void hold(const double seconds) noexcept { delay_ = seconds; }
    [[nodiscard]] std::uint8_t alpha() const noexcept { return alpha_; }
    [[nodiscard]] std::size_t pending() const noexcept { return lines_.size(); }

private:
    std::deque<std::string> lines_;
    double delay_{};
    std::uint8_t alpha_{};
};

} // namespace eawr::presentation::ui
