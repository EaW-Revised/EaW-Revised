#pragma once

// OPC-18: the highlight markers that battle scripts put on objects (the Highlight and Highlight_Small presentation calls). Engine
// free: the battle view draws the markers kept here.

#include "eawr/platform/live_session.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace eawr::viewer {

class ScriptHighlights {
public:
    struct Marker {
        std::uint64_t serial{}; // one per marker for the whole battle, so the view can tell markers apart
        bool small{};           // Highlight_Small's marker
        double height{};        // raised this far along the object's up axis, in world units
    };
    struct Object {
        std::vector<Marker> markers; // oldest first
        bool holds_newest{};         // the object still holds its newest marker, the one Highlight(false) takes off
    };

    // Keeps a Highlight or Highlight_Small call (words: the object, 1 or 0, the height as raw fixed point) until the frame shows
    // its tick. False for any other call.
    bool stage(const platform::LivePresentationCall& call) {
        const bool small = call.name == "Highlight_Small";
        if (!small && call.name != "Highlight") return false;
        Staged staged{call.tick, small};
        if (call.arguments.size() != 3 || !number(call.arguments[0], staged.object) || !number(call.arguments[2], staged.raw_height))
            return true;
        if (call.arguments[1] != "1" && call.arguments[1] != "0") return true;
        staged.on = call.arguments[1] == "1";
        staged_.push_back(staged);
        return true;
    }

    // Applies, in script order, the calls whose script service the presented tick has passed (their object exists in the frame
    // then), and takes every marker off an object that `alive` no longer reports.
    template <typename Alive>
    void update(const double presented_tick, const Alive& alive) {
        std::size_t done = 0;
        for (; done < staged_.size() && presented_tick >= static_cast<double>(staged_[done].tick + 1); ++done) apply(staged_[done]);
        staged_.erase(staged_.begin(), staged_.begin() + static_cast<std::ptrdiff_t>(done));
        std::erase_if(objects_, [&](const auto& entry) { return !alive(entry.first); });
    }

    [[nodiscard]] const std::map<std::uint64_t, Object>& objects() const { return objects_; }
    [[nodiscard]] bool empty() const { return objects_.empty() && staged_.empty(); }

private:
    struct Staged {
        std::uint64_t tick{};
        bool small{};
        bool on{};
        std::uint64_t object{};
        std::int64_t raw_height{};
    };

    template <typename Number>
    static bool number(const std::string& word, Number& out) {
        const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), out);
        return error == std::errc{} && end == word.data() + word.size();
    }

    // Each Highlight(true) adds a marker and the object holds the newest; Highlight(false) of either size takes the held one off
    // and leaves the older ones until the object goes.
    void apply(const Staged& call) {
        if (call.on) {
            auto& object = objects_[call.object];
            object.markers.push_back({next_serial_++, call.small,
                static_cast<double>(call.raw_height) / static_cast<double>(sim::math::Fixed::scale)});
            object.holds_newest = true;
            return;
        }
        const auto found = objects_.find(call.object);
        if (found == objects_.end() || !found->second.holds_newest) return;
        found->second.markers.pop_back();
        found->second.holds_newest = false;
        if (found->second.markers.empty()) objects_.erase(found);
    }

    std::vector<Staged> staged_; // in script order, so ticks never go down
    std::map<std::uint64_t, Object> objects_;
    std::uint64_t next_serial_{1};
};

} // namespace eawr::viewer
