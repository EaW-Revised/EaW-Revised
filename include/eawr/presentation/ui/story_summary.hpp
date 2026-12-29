#pragma once

// The story summary behind the story-arc button (WST-58, docs/behaviour/walks/gc-story.md), engine-free: the
// dialog file's chapter text and the goal list / tab / selection / open-refresh-flash model that consumes the session's
// unhashed summary and goal requests. It owns no simulation state; the goal rows live with the campaign session.
//
// Dialog file grammar (WST-83..85): `[CHAPTER n]` starts a chapter; `TITLE key` sets the header; each `TEXT key` is one line
// of body text in the colour set by the last `TEXTCOLOR r g b [a]` before it (the colour stays until the next one);
// `EXTRA_TEXT` adds the lines a script gave the event; `NEWLINE n` adds n blank rows; `WAIT n` holds what follows for n
// milliseconds of real time; `SFX name` starts a sound event; `MOVIE name` (looping) and `MOVIE_ONCE name` play the speaker's
// hologram, `STOPMOVIE` ends it; `DIALOG name` starts a speech event and `WAIT_SPEECH` holds what follows until it has ended.
// `IMAGE`, `CLEARIMAGE` and `MUSIC` are not read here. `#` comments are skipped.

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::ui {

using StoryColour = std::array<std::uint8_t, 4>; // r g b a

// One keyword of a chapter, in file order.
struct StoryStep {
    enum class Kind : std::uint8_t { title, text, extra_text, colour, blank, wait, sound, movie, movie_once, stop_movie, speech, wait_speech };
    Kind kind{};
    std::string key{};      // title, text: the text key; sound, movie, movie_once, speech: the event's or movie's name
    StoryColour colour{};   // colour
    std::uint32_t count{};  // blank: rows; wait: milliseconds
    bool operator==(const StoryStep&) const = default;
};

struct StoryChapterText {
    std::vector<StoryStep> steps;
    // The first TEXT line's key: the goal's name in the goal list (WST-138), or empty.
    [[nodiscard]] std::string first_text_key() const;
};

// The chapter's text, or nothing when the file has no such chapter.
[[nodiscard]] std::optional<StoryChapterText> story_dialog_chapter(std::string_view file_text, std::int64_t chapter);

// WST-56: what the text keys and objects of a script's lines read as. An unknown type or object is nullopt.
class StoryTextNames {
public:
    virtual ~StoryTextNames() = default;
    [[nodiscard]] virtual std::string text(std::string_view key) const = 0; // a missing key reads as itself
    [[nodiscard]] virtual std::optional<std::string> named_type(std::string_view name) const = 0;
    [[nodiscard]] virtual std::optional<std::string> type(std::uint64_t id) const = 0;
    [[nodiscard]] virtual std::optional<std::string> object(std::uint64_t id) const = 0;
};
// The lines of an event's extra text from its tokens (`line:<text id>`, then its arguments `text:`, `int:`, `name:`, `type:`
// or `object:`): each line's text with its arguments put in for the `%s` of the text, in order.
[[nodiscard]] std::vector<std::string> story_extra_lines(std::span<const std::string> tokens, const StoryTextNames& names);

// WST-83/137: plays a chapter into the recap list the way the original does: keywords run in file order, and a WAIT holds the
// rest until that many milliseconds of real time have passed. A goal selected later starts at the top again. The header and
// the text colour are not part of a chapter: they keep their last value until a TITLE or a TEXTCOLOR replaces them.
class StoryPlayback final {
public:
    struct Line { std::string text; StoryColour colour; bool operator==(const Line&) const = default; };
    class Source {
    public:
        virtual ~Source() = default;
        [[nodiscard]] virtual std::string text(std::string_view key) const = 0;
        // The event's lines, read when the EXTRA_TEXT keyword runs: what the script wrote last.
        [[nodiscard]] virtual std::vector<std::string> extra_lines() const = 0;
        // An SFX keyword runs: start this sound event once. Nothing stops it, not even closing the window.
        virtual void sound(std::string_view name) const = 0;
        // A MOVIE or MOVIE_ONCE keyword runs: the movie replaces the one that plays. Another goal does not end it by itself.
        virtual void movie(std::string_view name, bool loop) const = 0;
        virtual void stop_movie() const = 0;
        // A DIALOG keyword runs: every speech stops and this one starts. False when no speech can end here (no audio), so
        // that WAIT_SPEECH does not wait for it.
        [[nodiscard]] virtual bool speech(std::string_view name) const = 0;
    };
    void restart(); // another goal is shown: an empty list, the first keyword next; a speech goes on
    void closed();  // the window closed: a new one opens without a header
    void speech_ended() { speaking_ = false; } // a speech ran out or could not start
    // A page's speech has not ended yet: closing the window has to stop it.
    [[nodiscard]] bool speaking() const noexcept { return speaking_; }
    // Runs every keyword that is due. True when the header or the list changed.
    bool advance(const StoryChapterText& chapter, std::uint64_t now_ms, const Source& source);
    [[nodiscard]] const std::string& header() const noexcept { return header_; }
    [[nodiscard]] const std::vector<Line>& lines() const noexcept { return lines_; }
private:
    std::size_t next_{};
    std::uint64_t due_{};
    StoryColour colour_{255, 255, 255, 255};
    std::string header_;
    std::vector<Line> lines_;
    bool speaking_{};
};

// WST-138: the vertical gradient a goal's name is drawn in.
struct StoryGoalColours { StoryColour top{}, bottom{}; bool operator==(const StoryGoalColours&) const = default; };
// Colours the listed goals in list order (one value per list fill: the text colour carries over from goal to goal).
class StoryGoalInk final {
public:
    [[nodiscard]] StoryGoalColours next(const StoryChapterText& chapter, bool completed, bool viewed);
private:
    StoryColour full_{0x80, 0x80, 0xFF, 0xFF}, dimmed_{0x80, 0x80, 0x80, 0xFF};
};

// One holocron goal as the summary lists it (a mirror of the session's published goal row).
struct StoryGoalRow {
    std::string tag, dialog;
    std::int64_t chapter{};
    bool completed{}, hidden{}, remove_after_viewed{};
    std::string subplot{}, event{}; // WST-68: whose extra text the goal shows
    bool operator==(const StoryGoalRow&) const = default;
};

// WST-70/144: what a quiet mission tells the player besides the flashing button: the faction's transmission line, and its
// mission-added sound when the event asks for it.
struct StoryQuietNotice {
    bool line{};
    std::string sound; // Play immediately, independently of the advisor queue.

    // WST-144: interrupt the current delay and leave the urgent cue to the advisor.
    template<class Line>
    void enqueue(std::deque<Line>& queue, double& delay, Line entry) const {
        if (!line) return;
        entry.urgent = true;
        queue.push_front(std::move(entry));
        delay = 0;
    }

    bool operator==(const StoryQuietNotice&) const = default;
};
[[nodiscard]] StoryQuietNotice story_quiet_notice(std::string_view text, std::string_view mission_sound, bool sound_on);

// The summary's visible state. `open` shows the chapter (a centred popup); `refresh` re-reads the chapter only when
// the summary is already open; `flash_button` never opens it. `refresh_or_flash` chooses using this local visible state.
//
// The goal list is newest first (WST-68: every insertion prepends; an update of a known tag keeps its place). The Active
// tab lists goals not yet completed, the Completed tab the others; a hidden goal is on neither. Reading a goal's chapter
// marks it viewed; closing the summary drops goals that are both viewed and remove-after-viewed (WST-68). Viewed is local
// presentation state, not saved: a loaded game starts with every goal unviewed (a named deviation, HCB-71).
class StorySummary final {
public:
    enum class Request { open, refresh, flash_button, refresh_or_flash };
    enum class Tab { active, completed };

    void request(Request action, std::string_view tag, std::int64_t chapter);
    // Closing deletes the goals that are viewed and remove-after-viewed; returns how many went.
    std::size_t close();
    [[nodiscard]] bool visible() const noexcept { return visible_; }
    // WST-96: one nested pause belongs to an open single-player summary. The
    // caller submits the existing galaxy pause/resume command only on a change.
    [[nodiscard]] std::optional<bool> galactic_pause_change(bool multiplayer) noexcept {
        const bool requested = visible_ && !multiplayer;
        if (requested == galaxy_pause_) return std::nullopt;
        galaxy_pause_ = requested;
        return requested;
    }
    // The open window holds that pause now.
    [[nodiscard]] bool holds_galactic_pause() const noexcept { return galaxy_pause_; }
    [[nodiscard]] bool button_flashing() const noexcept { return flashing_; }
    void stop_button_flash() noexcept { flashing_ = false; }
    void button_pressed() noexcept { stop_button_flash(); }
    // The goal whose chapter is shown, empty when the shown tab has no goal.
    [[nodiscard]] const std::string& tag() const noexcept { return tag_; }
    [[nodiscard]] std::int64_t chapter() const noexcept { return chapter_; }
    [[nodiscard]] Tab tab() const noexcept { return tab_; }
    // Bumps on every change the panel must redraw.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

    // The mirrored goal rows. `set_goal` inserts a new tag at the front and replaces a known tag in place.
    void set_goal(StoryGoalRow row);
    void erase_goal(std::string_view tag);
    void clear_goals();
    [[nodiscard]] bool has_goals() const noexcept; // any non-hidden goal, on either tab (WGUI-36 button gate)
    [[nodiscard]] const std::vector<StoryGoalRow>& goals() const noexcept { return goals_; }
    // The rows on the shown tab, newest first.
    [[nodiscard]] std::vector<const StoryGoalRow*> rows() const;
    [[nodiscard]] const StoryGoalRow* selected() const;
    [[nodiscard]] bool viewed(std::string_view tag) const;
    // WST-138: whether the goal had been read when the list was last filled (the window opened or refreshed, or a tab was
    // chosen). Reading a goal does not recolour the list that is up.
    [[nodiscard]] bool listed_viewed(std::string_view tag) const;
    // Changes when the shown chapter starts over although the same goal may be shown: the window opened or a tab was chosen.
    [[nodiscard]] std::uint64_t showing() const noexcept { return showing_; }

    // The user's choices. Choosing a tab selects its first goal (or none); selecting a goal shows its chapter.
    void choose_tab(Tab tab);
    void select(std::string_view tag);

private:
    [[nodiscard]] const StoryGoalRow* find(std::string_view tag) const;
    void settle_selection();
    void mark_viewed();
    bool visible_{}, flashing_{}, galaxy_pause_{};
    Tab tab_{Tab::active};
    std::string tag_;
    std::int64_t chapter_{};
    std::vector<StoryGoalRow> goals_;
    std::vector<std::string> viewed_, listed_viewed_;
    std::uint64_t revision_{}, showing_{};
};

} // namespace eawr::presentation::ui
