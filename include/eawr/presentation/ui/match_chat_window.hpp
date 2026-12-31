#pragma once

// The in-game chat window and input (#9181, docs/ui/mp-chat-window.md). Engine-free: the data file, the line formatting,
// the wrapped message window and the input state. The viewer draws it (apps/viewer/src/match_chat_overlay.*); the
// service it reads is eawr/net/match_chat_hub.hpp, adapted to the plain input types below (this model does not link the
// net layer).
//
// Authored-data path. The chat DIALOG (`IDD_INGAME_CHAT_DIALOG`: the edit line and the team-only check box) comes from
// the effective guidialogs.rc / GUIDialogs.xml through the dialog catalogue, so a mod's own dialog wins. The MESSAGE
// WINDOW's numbers (position, font, wrap width, expiry, line count, fade, order) and the text keys are retail CODE
// numbers (WGUI-82/83/85/152, WGUI-151), which no retail XML carries: they ship as the defaults of
// `Data/XML/RevisedMpChat.xml`, each with its source tag, and nothing here repeats them. A mod overrides the file; a
// valid higher layer replaces a lower one whole (as the build tray and planet search do); an invalid one is skipped and
// reported once. No file in any layer: no chat window, and no built-in numbers to fall back on.

#include "eawr/data/xml.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <utility>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::vfs { class Vfs; }

namespace eawr::presentation::ui::match_chat {

inline constexpr std::string_view style_path = "Data/XML/RevisedMpChat.xml";

// The message window, as data (WGUI-82/83/85/152).
struct WindowStyle final {
    double x{}, y{};              // the upper-left corner, shares of the screen width and height
    std::string font_name;        // as the data names it ("Arial")
    bool font_bold{};
    double font_size{};           // in the retail 1024 x 768 reference's points
    bool fade{};                  // lines fade while they move; false: they just stay and expire
    bool oldest_at_top{};
    double wrap_width{};          // a share of the screen width
    std::uint64_t expiry_ms{};    // wall time a line stays
    std::uint32_t max_lines{};    // the pre-append eviction keeps max_lines - 1 (WGUI-83)
    std::string dialog_name;      // the authored chat dialog
    std::string edit_control;     // its edit line
    std::string team_control;     // its team-only check box
    std::string all_key, team_key, left_key; // retail text keys: the (All) / (Team) labels and "has left the game"
    // Project texts and look (not retail values): the spectator tag and the notices' wording keys, and the notice colour.
    std::string spectator_key, rate_limited_key, too_long_key, not_sent_key, spectator_allies_key;
    std::array<std::uint8_t, 4> notice_rgba{};
    friend bool operator==(const WindowStyle&, const WindowStyle&) = default;
};

template <typename T>
struct Parsed final {
    std::optional<T> value;
    std::string error;
};
template <typename T>
struct Loaded final {
    std::optional<T> value;
    bool invalid{};
    std::string first_error;
};

[[nodiscard]] Parsed<WindowStyle> parse_window_style(const data::XmlDocument& document);
// Layered load (lowest layer first, a valid file replaces the one below it whole).
[[nodiscard]] Loaded<WindowStyle> load_window_style(const vfs::Vfs& files);

// What the window reads: the local viewer's already-filtered lines (net::ChatSnapshot, adapted by the viewer).
struct SeatIn final {
    std::string name;
    std::uint32_t colour_index{};
};
struct LineIn final {
    std::uint64_t sequence{};  // 0 for a local system line
    std::uint32_t sender{};
    bool allies{};             // the ALLIES channel (shown "(Team)")
    bool spectator{};          // the sender is a bystander: shown with the spectator tag
    bool system{};             // "<name> has left the game"
    std::string text;
    // DC-7 #8374: a system line that announces an executed cheat, "<name> used <text>"; `announcement` is its identity
    // (a departure line counts its own).
    bool cheat{};
    std::uint64_t announcement{};
    std::optional<SeatIn> former{}; // hot join: who said it, when somebody else plays the seat now
};
struct SnapshotIn final {
    std::vector<LineIn> lines;   // oldest first
    std::vector<SeatIn> seats;   // by peer position
    std::uint64_t lost_lines{};
    bool self_spectator{};
};
// A send attempt's result (mirrors net::ChatPostResult).
enum class SendResult : std::uint8_t { sent, empty, too_long, rate_limited, not_allowed, send_failed };

// How the window words a line. `text_of` resolves a text key (the retail key as the text database holds it; a missing key
// reads as written). `name_of` is the seat's display name.
// A non-owning reference to a callable that outlives the call (project headers do not include <functional>).
template <typename Signature>
class FunctionRef;
template <typename Result, typename... Arguments>
class FunctionRef<Result(Arguments...)> final {
public:
    template <typename Callable>
    FunctionRef(const Callable& callable) noexcept  // NOLINT: implicit on purpose, as a function argument
        : object_(&callable), call_([](const void* object, Arguments... arguments) -> Result {
              return (*static_cast<const Callable*>(object))(std::forward<Arguments>(arguments)...);
          }) {}
    Result operator()(Arguments... arguments) const { return call_(object_, std::forward<Arguments>(arguments)...); }
private:
    const void* object_;
    Result (*call_)(const void*, Arguments...);
};
using TextOf = FunctionRef<std::string(std::string_view)>;

// "Name (All): text", "Name (Team): text", "[Spec] Name (All): text", and the system line "Name has left the game"
// (WGUI-151: the sender's display name, the localised all/team label and ": ", then the text).
[[nodiscard]] std::string format_line(const LineIn& line, const SnapshotIn& snapshot,
    const WindowStyle& style, const TextOf& text_of);

// Wraps `text` to `max_width` measured by `measure` (the same font that draws it): at spaces, a word wider than the width
// is cut at a UTF-8 boundary. Never returns an empty list for a non-empty text.
using Measure = FunctionRef<double(std::string_view)>;
[[nodiscard]] std::vector<std::string> wrap(std::string_view text, double max_width, const Measure& measure);

// One displayed line of the message window.
struct Row final {
    std::string text;
    std::uint32_t colour_index{};   // the sender's lobby colour index; the window maps it to the data's colour
    bool notice{};                  // a local notice (rate cap, refused send): drawn in the notice colour
    std::uint64_t expires_ms{};
    std::uint32_t sender{};          // peer position, used to resolve the current match colour
    friend bool operator==(const Row&, const Row&) = default;
};

using SeatColour = std::optional<std::array<std::uint8_t, 3>>;
struct PeerColour final { bool active{}; SeatColour colour; };

// Match-chat sender IDs index peers, while a campaign battle assigns colours by seat.
// Keep the last active colour when a seat leaves the controller policy.
template <class Bindings, class Resolve>
void update_peer_colours(std::vector<SeatColour>& colours, const Bindings& bindings, const Resolve& resolve) {
    for (const auto& [peer, seat] : bindings) {
        if (peer >= colours.size()) colours.resize(static_cast<std::size_t>(peer) + 1);
        const auto value = resolve(seat);
        if (value.active || !colours[peer]) colours[peer] = value.colour;
    }
}

template <class Roster, class Resolve>
[[nodiscard]] std::vector<SeatColour> roster_peer_colours(const Roster& roster, const Resolve& resolve) {
    std::vector<SeatColour> colours;
    colours.reserve(roster.size());
    for (const auto& seat : roster) colours.push_back(resolve(seat.player));
    return colours;
}
[[nodiscard]] inline SeatColour row_seat_colour(const Row& row, std::span<const SeatColour> colours) {
    return !row.notice && row.sender < colours.size() ? colours[row.sender] : std::nullopt;
}

// The message window. Wall time only (not sim time, not the pause state). Feed it the hub's snapshot; it adds each line it
// has not shown, wrapped, one row per wrapped line (WGUI-151); removes expired rows from the oldest end (WGUI-85) and evicts
// the oldest while the count would pass max_lines - 1 before an append (WGUI-83).
class Window final {
public:
    explicit Window(WindowStyle style) : style_(std::move(style)) {}
    [[nodiscard]] const WindowStyle& style() const noexcept { return style_; }
    void update(const SnapshotIn& snapshot, std::uint64_t now_ms, double wrap_pixels, const Measure& measure, const TextOf& text_of);
    // A local notice (the result of a send that did not go out), wrapped and expiring like any line.
    void notice(std::string text, std::uint64_t now_ms, double wrap_pixels, const Measure& measure);
    void expire(std::uint64_t now_ms);
    // #10816: the chat session ended: no rows, and the next session's sequences and announcements start anew.
    void clear() { rows_.clear(); shown_.clear(); shown_system_.clear(); shown_cheats_.clear(); dirty_ = true; }
    [[nodiscard]] const std::deque<Row>& rows() const noexcept { return rows_; }
    // Whether the rows differ from the last call (a redraw is due).
    [[nodiscard]] bool take_dirty() noexcept { const bool value = dirty_; dirty_ = false; return value; }
private:
    void append(Row row, std::uint64_t now_ms);
    WindowStyle style_;
    std::deque<Row> rows_;
    std::vector<std::uint64_t> shown_;   // sequences already shown (bounded by the snapshot's history)
    std::vector<std::pair<std::uint32_t, std::uint64_t>> shown_system_; // sender and which departure of that seat
    std::vector<std::uint64_t> shown_cheats_; // DC-7 #8374: cheat announcements already shown
    bool dirty_{};
};

// What a send attempt's result words as a notice; the empty key means no notice (sent, or an empty line).
[[nodiscard]] std::string notice_key(SendResult result, const WindowStyle& style);

// The input line. Opening restores the retained team-only choice (WGUI-148); a spectator has no team-only (ALL only,
// shown [Spec]); Enter submits a non-empty line, keeps the box open with an empty line and the choice stored (WGUI-149);
// Escape closes. Opening never pauses anything: this model has no way to ask for a pause.
class Input final {
public:
    enum class Result : std::uint8_t { none, submitted, closed };
    struct Submission { std::string text; bool team_only{}; };

    void open(bool spectator);
    void close() noexcept { open_ = false; text_.clear(); }
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    // Tab while the box is open; a spectator's box has no such choice.
    void toggle_team_only() noexcept { if (open_ && !spectator_) team_only_ = !team_only_; }
    // The check box was clicked (or read back before a send): the choice is the box's.
    void set_team_only(bool value) noexcept { if (open_ && !spectator_) team_only_ = value; }
    [[nodiscard]] bool team_only() const noexcept { return team_only_ && !spectator_; }
    [[nodiscard]] bool spectator() const noexcept { return spectator_; }
    void set_text(std::string text) { text_ = std::move(text); }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    // Enter pressed in the box (or the send button): the submission, if any.
    [[nodiscard]] Result submit(Submission& out);
    // Escape pressed in the box.
    [[nodiscard]] Result cancel() noexcept { if (!open_) return Result::none; close(); return Result::closed; }
private:
    bool open_{}, team_only_{}, spectator_{};
    std::string text_;
};

} // namespace eawr::presentation::ui::match_chat
