#pragma once
// The rules of the last passes on the 3D picture (stored-value decode, bloom). The driver can refuse a buffer, a
// pipeline or a uniform set while the window changes size, and grant it a moment later. A pass then sits out the frame
// and looks again at the next one: a bad frame never switches it off for the rest of the battle. Bloom works on decoded
// colours only, so it follows a decode that ran. No engine types, so the rules are unit tested on the CPU.
// Render thread only.

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace eawr::presentation::godot_backend {

// What the log and the player get while a pass cannot run, per picture (the id of its render target).
class PictureGates final {
public:
    enum class Note : std::uint8_t { none, lost, back };

    struct Result final {
        Note note{Note::none}; // at most one line for the log
        std::uint64_t skipped{}; // with Note::back: frames without the pass since the last such line
        std::uint64_t missing_ms{}; // how long the pass has been missing by now
    };

    // Once per frame and picture. After a line about a loss the next one waits, so a picture that comes and goes does not
    // fill the log.
    [[nodiscard]] Result observe(const std::uint64_t picture, const bool ran, const std::uint64_t now_ms) {
        const auto found = entries_.find(picture);
        if (ran) {
            if (found == entries_.end()) return {};
            Entry& entry = found->second;
            entry.missing = false;
            if (entry.reported) {
                entry.reported = false;
                const std::uint64_t skipped = entry.skipped;
                entry.skipped = 0;
                return {.note = Note::back, .skipped = skipped, .missing_ms = 0};
            }
            if (now_ms - entry.reported_ms >= quiet_ms) entries_.erase(found);
            return {};
        }
        const bool fresh = found == entries_.end();
        Entry& entry = fresh ? entries_[picture] : found->second;
        // A picture that was not drawn for a while (a hidden view, a battle in between) starts its time anew.
        if (!entry.missing || now_ms - entry.last_ms > drawn_gap_ms) entry.since_ms = now_ms;
        entry.missing = true;
        entry.last_ms = now_ms;
        ++entry.skipped;
        Result result{.note = Note::none, .skipped = 0, .missing_ms = now_ms - entry.since_ms};
        if (entry.reported || (!fresh && now_ms - entry.reported_ms < quiet_ms)) return result;
        entry.reported = true;
        entry.reported_ms = now_ms;
        result.note = Note::lost;
        return result;
    }

    static constexpr std::uint64_t quiet_ms = 10'000;
    static constexpr std::uint64_t drawn_gap_ms = 1'000;

private:
    struct Entry final {
        std::uint64_t reported_ms{};
        std::uint64_t since_ms{};
        std::uint64_t last_ms{};
        std::uint64_t skipped{};
        bool missing{};
        bool reported{};
    };
    std::unordered_map<std::uint64_t, Entry> entries_; // only pictures that were missing lately
};

// Building the programs of a pass. A shader that does not compile never will; a refusal is tried again after a pause.
class BuildGate final {
public:
    [[nodiscard]] constexpr bool may_try(const std::uint64_t now_ms) const noexcept { return !failed_ && now_ms >= next_ms_; }
    constexpr void refused(const std::uint64_t now_ms) noexcept { next_ms_ = now_ms + pause_ms; }
    constexpr void not_compiled() noexcept { failed_ = true; }
    [[nodiscard]] constexpr bool hopeless() const noexcept { return failed_; }

    static constexpr std::uint64_t pause_ms = 500;

private:
    std::uint64_t next_ms_{};
    bool failed_{};
};

// How this frame's picture can be decoded. Without its samples (or their program) an MSAA frame is decoded from the
// engine's resolve, which only averages before the clamp instead of after it.
enum class DecodePath : std::uint8_t { none, resolved, samples };

[[nodiscard]] constexpr DecodePath decode_path(const bool color, const bool resolved_program, const bool samples,
                                               const bool samples_program) noexcept {
    if (!color) return DecodePath::none;
    if (samples && samples_program) return DecodePath::samples;
    return resolved_program ? DecodePath::resolved : DecodePath::none;
}

// A frame without a decode would be shown far too bright, so it is made dark. After this long the driver will not relent,
// and a bright scene can at least be played; the same when the shader will never compile.
inline constexpr std::uint64_t dark_at_most_ms = 5'000;

[[nodiscard]] constexpr bool keep_dark(const std::uint64_t missing_ms, const bool hopeless) noexcept {
    return !hopeless && missing_ms < dark_at_most_ms;
}

// The one answer per frame: which picture holds decoded colours. The decode runs first and sets it, bloom takes it.
class DecodedPicture final {
public:
    constexpr void begin() noexcept { picture_ = 0; }
    constexpr void done(const std::uint64_t picture) noexcept { picture_ = picture; }
    [[nodiscard]] constexpr bool take(const std::uint64_t picture) noexcept {
        const bool decoded = picture != 0 && picture_ == picture;
        picture_ = 0;
        return decoded;
    }

private:
    std::uint64_t picture_{};
};

// Pictures a pass needs together: all of them fit, or none is kept. A size the driver refused is tried again after a
// pause, another size at once.
class PictureSets final {
public:
    // `ready(index)`: the picture exists and has the right size, format and use. `drop()` frees the whole set;
    // `make(index)` creates one.
    template <typename Ready, typename Drop, typename Make>
    [[nodiscard]] bool ensure(const std::uint64_t owner, const std::int32_t width, const std::int32_t height,
                              const std::size_t count, const std::uint64_t now_ms, const Ready& ready, const Drop& drop,
                              const Make& make) {
        const auto complete = [&] {
            for (std::size_t index = 0; index < count; ++index) {
                if (!ready(index)) return false;
            }
            return true;
        };
        if (complete()) return true;
        const auto refused = refused_.find(owner);
        if (refused != refused_.end() && refused->second.width == width && refused->second.height == height
            && now_ms < refused->second.next_ms) return false;
        drop();
        for (std::size_t index = 0; index < count; ++index) {
            make(index);
            if (ready(index)) continue;
            drop();
            refused_[owner] = {.width = width, .height = height, .next_ms = now_ms + pause_ms};
            return false;
        }
        refused_.erase(owner);
        return true;
    }

    static constexpr std::uint64_t pause_ms = 500;

private:
    struct Refused final {
        std::int32_t width{}, height{};
        std::uint64_t next_ms{};
    };
    std::unordered_map<std::uint64_t, Refused> refused_;
};

} // namespace eawr::presentation::godot_backend
