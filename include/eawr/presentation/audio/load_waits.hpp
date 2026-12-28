#pragma once

#include <optional>
#include <utility>

// What battle audio does while a file it wants is still being loaded. Both rules hold the choice that was already made:
// no random number is drawn again and no voice or music stream is stopped for a file that cannot play yet.
namespace eawr::presentation::audio {

// SND-44: the queue's front speech waits in place until all its files are loaded; nothing behind it is asked for or
// overtakes it. `ready(file)` answers for one file and requests it when it is not loaded, so every file is asked.
// False for an empty queue.
template<class Queue, class Ready>
[[nodiscard]] bool front_speech_ready(const Queue& queue, const Ready& ready) {
    const auto* front = queue.front();
    if (front == nullptr) return false;
    bool all = true;
    for (const auto& file : front->event->files) all = ready(file) && all;
    return all;
}

// The one music cue that waits for its file. The latest cue wins, and it is handed back unchanged.
template<class Cue>
class PendingMusic final {
public:
    // True when the cue can play now (nothing waits any more); otherwise it is kept.
    [[nodiscard]] bool admit(const Cue& cue, const bool ready) {
        if (ready) cue_.reset();
        else cue_ = cue;
        return ready;
    }
    // The waiting cue, once, when `loaded(cue)` says its file has arrived.
    template<class Loaded>
    [[nodiscard]] std::optional<Cue> take(const Loaded& loaded) {
        if (!cue_ || !loaded(*cue_)) return std::nullopt;
        return std::exchange(cue_, std::nullopt);
    }
    // While a cue waits, a stream that ends does not ask the director for another one.
    [[nodiscard]] bool waiting() const noexcept { return cue_.has_value(); }
    // Whether the waiting cue is one that `matches(cue)` accepts; it stays waiting.
    template<class Matches>
    [[nodiscard]] bool waits_for(const Matches& matches) const { return cue_ && matches(*cue_); }
    void reset() noexcept { cue_.reset(); }

private:
    std::optional<Cue> cue_;
};

} // namespace eawr::presentation::audio
