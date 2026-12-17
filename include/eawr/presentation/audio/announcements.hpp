#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>

#include "eawr/core/flat_id_map.hpp"

namespace eawr::presentation::audio {

// SND-42/64: consume eligibility before playback admission. A requested type
// cue suppresses first-enemy handling for this service call only.
class SightingAnnouncements final {
public:
    enum class Cue { none, type, enemy };
    [[nodiscard]] Cue observe(bool& type_seen, bool announce_type, bool busy_2d,
                              bool authored_type_cue, bool eligible_enemy) noexcept {
        if (announce_type && !type_seen) {
            type_seen = true;
            if (!busy_2d && authored_type_cue) return Cue::type;
        }
        if (eligible_enemy && !enemy_seen_) {
            enemy_seen_ = true;
            return Cue::enemy;
        }
        return Cue::none;
    }
    [[nodiscard]] bool enemy_seen() const noexcept { return enemy_seen_; }
    // OPC-24: the script's Allow_Enemy_Sighted_VO: off counts an enemy as already sighted, on arms the next sighting.
    void set_enemy_seen(const bool seen) noexcept { enemy_seen_ = seen; }
private:
    bool enemy_seen_{};
};

// SND-42/64, SND-E54, WSU-03: each object has its own fog-service countdown. A settled
// object is serviced once per 30 logical frames; while its fade differs from its target
// (by at least 0.0001) it is serviced every frame and the countdown restarts. A new object
// is due on the first frame it is tracked (the starting phase is not sourced).
class SightingService final {
public:
    static constexpr std::uint32_t period_frames = 30;
    static constexpr double fade_epsilon = 0.0001;
    // One logical frame for one object; true when the sighting handlers run now.
    [[nodiscard]] bool tick(std::uint64_t entity, bool visible, double opacity) {
        auto* slot = countdown_.find(entity);
        const bool inserted = slot == nullptr;
        std::uint32_t& left = inserted ? countdown_[entity] : slot->second; // a new object starts at 0
        if (!inserted && left > 0) --left;
        if (left != 0 && std::abs((visible ? 1.0 : 0.0) - opacity) < fade_epsilon) return false;
        left = period_frames;
        return true;
    }
    // Drops objects the session no longer holds; call with the live count now and then.
    template<class Alive>
    void retain(const Alive& alive) {
        countdown_.erase_if([&](const std::uint64_t entity, const std::uint32_t&) { return !alive(entity); });
    }
    [[nodiscard]] std::size_t tracked() const noexcept { return countdown_.size(); }
private:
    core::FlatIdMap<std::uint32_t> countdown_;
};

// SND-44: FIFO, including duplicates; only the front is serviced. Storage is
// reserved here rather than allocated on a presentation frame. Full admission
// is a reported viewer safety limit, not a sourced speech cooldown.
template<class Event, std::size_t Capacity = 256>
class SpeechQueue final {
public:
    static_assert(Capacity > 0);
    // `story_line` is the story's id for a line a story reward queued (WST-108), zero for every other speech.
    struct Entry { const Event* event{}; std::string_view reason; std::uint64_t story_line{}; };
    [[nodiscard]] bool push(const Event* event, std::string_view reason, std::uint64_t story_line = 0) noexcept {
        if (event == nullptr || size_ == Capacity) return false;
        entries_[(begin_ + size_) % Capacity] = {event, reason, story_line};
        ++size_;
        return true;
    }
    [[nodiscard]] const Entry* front() const noexcept { return size_ ? &entries_[begin_] : nullptr; }
    void pop() noexcept {
        if (size_ == 0) return;
        begin_ = (begin_ + 1) % Capacity;
        --size_;
    }
    void clear() noexcept { begin_ = 0; size_ = 0; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    template<class Predicate>
    [[nodiscard]] bool contains(const Predicate& predicate) const {
        for (std::size_t i = 0; i < size_; ++i)
            if (predicate(*entries_[(begin_ + i) % Capacity].event)) return true;
        return false;
    }
private:
    std::array<Entry, Capacity> entries_{};
    std::size_t begin_{};
    std::size_t size_{};
};

// WST-108: a story's speech lines (each with its id `line`) go into the queue in order, skipping those at or below `queued`;
// a line the full queue refuses, and every line after it, waits for the next offer. The caller offers the same list again every
// frame, not only when the story publishes a new one, so a refused line is never stranded. `event_of(line)` names its event;
// `queued_line(line, event)` is told of each line queued. Returns the id of the last line queued.
template<class Queue, class Lines, class EventOf, class Queued>
[[nodiscard]] std::uint64_t offer_story_lines(Queue& queue, const Lines& lines, std::uint64_t queued, std::string_view reason,
    const EventOf& event_of, const Queued& queued_line) {
    for (const auto& line : lines) {
        if (line.line <= queued) continue;
        const auto* event = event_of(line);
        if (!queue.push(event, reason, line.line)) break;
        queued = line.line;
        queued_line(line, event);
    }
    return queued;
}

// SND-48: one independent MP3 stream. Reserve before opening the file, so an
// equal/more important replacement that fails to open still retires the old
// handle. A refused lower-priority request leaves it intact.
class SpeechStream final {
public:
    using Handle = std::uint64_t;
    [[nodiscard]] bool admit(unsigned priority) noexcept {
        priority = std::clamp(priority, 1U, 5U);
        if (active_ && priority > priority_) return false;
        active_ = false;
        priority_ = priority;
        ++handle_;
        return true;
    }
    void opened() noexcept { active_ = true; }
    void finished(bool paused) noexcept { if (!paused) active_ = false; }
    [[nodiscard]] bool contains(Handle handle) const noexcept { return active_ && handle == handle_; }
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] Handle handle() const noexcept { return handle_; }
private:
    Handle handle_{};
    unsigned priority_{3};
    bool active_{};
};

// SND-61: an absolute ceiling before category/master gain. WAV voice responses
// and pending events do not activate it; a retained paused MP3 stream does.
[[nodiscard]] inline double speech_sfx_gain(double gain, bool stream_active, bool gui_dialog) noexcept {
    return stream_active && !gui_dialog ? std::min(gain, 0.3) : gain;
}

} // namespace eawr::presentation::audio
