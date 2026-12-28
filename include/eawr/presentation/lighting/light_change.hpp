#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::lighting {

// Which of a map's lights (environment records) a running battle shows, by the script calls that change it (R-SEL-06/07).
// Presentation only. Each call answers the record to draw, or nothing when the call changes nothing.
class LightChange final {
public:
    LightChange() = default;
    LightChange(std::vector<std::string> names, const std::uint32_t current) : names_(std::move(names)), current_(current) {}

    // R-SEL-06: zero-based and held inside the list. The light is set again even when it is the current one.
    [[nodiscard]] std::optional<std::uint32_t> select(const std::int64_t index) {
        if (names_.empty()) return std::nullopt;
        return current_ = held(index);
    }
    // R-SEL-07: on moves to the record named exactly `Cinematic` and remembers the one before it. With several, each later one
    // is taken in turn, so the last is drawn and the one before it is remembered. Off goes back, once.
    [[nodiscard]] std::optional<std::uint32_t> cinematic(const bool on) {
        std::optional<std::uint32_t> drawn;
        if (on) {
            for (std::uint32_t index = 0; index < names_.size(); ++index) {
                if (names_[index] != "Cinematic" || index == current_) continue;
                saved_ = current_;
                drawn = current_ = index;
            }
        } else if (saved_ && !names_.empty()) {
            drawn = current_ = held(*saved_);
            saved_.reset();
        }
        return drawn;
    }
    [[nodiscard]] std::uint32_t current() const noexcept { return current_; }

private:
    [[nodiscard]] std::uint32_t held(const std::int64_t index) const {
        const auto last = static_cast<std::int64_t>(names_.size()) - 1;
        return static_cast<std::uint32_t>(index < 0 ? 0 : index > last ? last : index);
    }
    std::vector<std::string> names_;
    std::uint32_t current_{};
    std::optional<std::uint32_t> saved_;
};

} // namespace eawr::presentation::lighting
