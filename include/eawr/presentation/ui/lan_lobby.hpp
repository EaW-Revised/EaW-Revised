#pragma once

// The LAN multiplayer screens' model (MNU-26 to MNU-29, docs/ui/menu-screens.md): the lobby's game
// list with its filter and sort, the chat lines, the local name and colour, the join checks, the
// host options and the staging rows with the start and accept checks. Engine-free: the viewer's
// EawrLanLobby draws it, a LobbyGameSource feeds its game list and the lockstep transport runs the match.
//
// Texts are text-database keys; the viewer resolves each through the text lookup, which shows a
// missing key as written (UI-T3). The sound names are not here: the screen resolves them from the
// effective sound data.

#include "eawr/sim/seat.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::presentation::ui {

// Field limits the retail edit boxes set (debug build, MNU-26/27). The chat history length is ours.
inline constexpr std::size_t lan_name_max = 20;
inline constexpr std::size_t lan_chat_max = 128;
inline constexpr std::size_t lan_game_name_max = 24;
inline constexpr std::size_t lan_password_max = 16;
inline constexpr std::size_t lan_chat_history = 200;
// The lobby uses the match domain's command-seat capacity.
inline constexpr std::size_t lan_command_seat_limit = sim::max_match_seats;
// The lobby's game list rebuilds when this much time passed since the last build (milliseconds).
inline constexpr std::uint32_t lan_game_list_refresh_ms = 1000;

// ---- Lobby (MNU-26) ----

// One game a host announces. Ping 0 means unknown and shows as "?".
struct LobbyGame {
    std::string name;
    std::string map;
    std::string game_type; // the host's game type key (TEXT_...), shown through the text lookup
    std::string address;   // where to join: "<ip>:<port>"; opaque to the model
    std::uint32_t players{1};     // humans
    std::uint32_t max_players{2}; // every seat of the room
    // Seats that are not open: humans, AI and closed (#4576). 0 = the source knows the humans only (an online room).
    std::uint32_t filled{};
    std::uint32_t ping_ms{};
    bool passworded{};
    bool version_matches{true};
    // Hot join: the match has started and its host gives free seats to new players. Joining asks the host.
    bool running{};
    std::uint32_t free_seats{}; // running only
    // Names of the players in the game, for the unique-name check. A running game names nobody.
    std::vector<std::string> player_names;
    // The source's id of the hosting player (0 when it has none), to find the host in players().
    std::uint64_t host{};

    std::string campaign_content{};
    bool other_mods{};

    [[nodiscard]] std::uint32_t taken() const noexcept { return filled ? filled : players; }
    [[nodiscard]] std::uint32_t open() const noexcept { return max_players > taken() ? max_players - taken() : 0; }

    friend bool operator==(const LobbyGame&, const LobbyGame&) = default;
};

// ADR-023: an invitation is resolved only at its selected service, never as a TCP address.
enum class LobbySourceKind : std::uint8_t { lan, online };
struct LanAddressTarget { std::string address; };
struct LanDiscoveryTarget { LobbyGame game; };
struct OnlineInvitationTarget { std::string service; std::string code; };
using LobbyJoinTarget = std::variant<LanAddressTarget, LanDiscoveryTarget, OnlineInvitationTarget>;
[[nodiscard]] LobbySourceKind join_target_source(const LobbyJoinTarget& target) noexcept;
// Slice-2a recommendation: 128-bit hex, ASCII whitespace/hyphens allowed when pasted.
[[nodiscard]] std::optional<std::string> normalize_invitation_code(std::string_view typed);

struct LobbyAttemptId {
    LobbySourceKind source{LobbySourceKind::lan};
    std::uint64_t generation{};
    friend bool operator==(const LobbyAttemptId&, const LobbyAttemptId&) = default;
};
enum class OnlineJoinStatus : std::uint8_t {
    paired, unavailable, access_denied, trust_failed, not_configured, busy,
};
struct OnlineJoinResult {
    LobbyAttemptId attempt;
    OnlineJoinStatus status{OnlineJoinStatus::not_configured};
};
// Safe player-facing text only; no backend diagnostics or invitation material.
[[nodiscard]] std::string_view online_join_notice(OnlineJoinStatus status) noexcept;
[[nodiscard]] std::string_view private_online_empty_notice() noexcept;

// Why a Campaign room's Create / Load Game press still waits (#6349). The campaign list loads on a worker for every press.
// The mounted mods' content digests (a SHA-256 of every file, minutes for a big mod the first time) only gate Load Game,
// which compares a save's mod list with the mounted one. A fresh host opens at once: its mod list is display only, and
// an unsettled digest leaves that mod's entry without a checksum, which guests see as an unchecked mod list.
enum class GalacticContentGate : std::uint8_t { open, loading_content, checking_mod_files };
enum class GalacticPress : std::uint8_t { host, load_game };
// The one decision the lobby screen's prefetch makes. `mod_digests_settled` is asked only for Load Game and only once the
// campaign list is in, so a fresh host never touches (let alone waits for) the digests.
template <class DigestsSettled>
[[nodiscard]] GalacticContentGate galactic_press_gate(const bool content_ready, const GalacticPress press,
                                                      DigestsSettled&& mod_digests_settled) {
    if (!content_ready) return GalacticContentGate::loading_content;
    if (press == GalacticPress::load_game && !mod_digests_settled()) return GalacticContentGate::checking_mod_files;
    return GalacticContentGate::open;
}
// The line shown while the gate is closed; the file counts (0 when unknown) go into the mod-files line.
[[nodiscard]] std::string galactic_content_gate_text(GalacticContentGate gate, std::uint64_t files_done,
                                                     std::uint64_t files_total);
// What a campaign room is waiting for, in plain words (owner 2026-11-19: no button stays greyed without saying why). One line, in the
// order the player needs to hear it: the player's own mod check, the campaign preparation, the saved game being restored, the
// content still loading, then other players still checking the host's mods or still loading the saved game. Empty: nothing waits.
struct LobbyWaitInput {
    std::string own_mod_check;                      // this player's mod check line while it runs
    std::string preparing;                          // the campaign preparation line
    std::string restoring;                          // the host's own saved game restore line
    std::string restore_refused;                    // #8952: the saved game was refused: the plain sentence and what to do next
    std::string content_loading;                    // the content gate line (Create / Load Game waiting)
    std::vector<std::string> answering_mods;        // players whose "Mods differ" prompt is open and unanswered (#9009)
    std::vector<std::string> checking_mods;         // players who have not finished checking the host's mods
    std::vector<std::string> loading_saved_game;    // players who have not restored the saved game yet
    std::string start_off;                          // the host's Start button is off and this is why (last: only when nothing above waits)
};
[[nodiscard]] std::string lobby_wait_line(const LobbyWaitInput& input);
// "A", "A and B", "A, B and 2 more": the names a waiting line lists (at most two are spelled out).
[[nodiscard]] std::string wait_names(const std::vector<std::string>& names);
// The note after a player's name in the room list: whether that player has finished checking the host's mods. Empty while the room
// does not know (a guest before the host's first report), so no row claims a state nobody reported.
[[nodiscard]] std::string mod_check_tag(bool known, bool done);
// The same note in three lengths, longest first (the first is mod_check_tag's): a small cell (a slot's stacked player lines, #8020)
// takes the longest that fits whole, so the state is never the part that is cut.
[[nodiscard]] std::array<std::string, 3> mod_check_tag_tiers(bool known, bool done);
// The optional four-letter-or-digit room code: trimmed, upper-cased, nothing else accepted.
[[nodiscard]] std::optional<std::string> normalize_short_code(std::string_view typed);

// ---- Online rooms (docs/net-online-lobby.md "One screen, two sources") ----

// How many rooms one page of the online list shows; refresh and paging step through the rest.
inline constexpr std::size_t online_rooms_per_page = 10;
struct OnlinePageView {
    std::size_t page{};  // the clamped page shown, from zero
    std::size_t pages{1};
    std::size_t first{}; // index of the page's first room
    std::size_t count{}; // rooms on this page
};
[[nodiscard]] OnlinePageView online_page(std::size_t total, std::size_t requested,
                                         std::size_t per_page = online_rooms_per_page) noexcept;

// The published state of the room the local player hosts.
enum class OnlineHostingPhase : std::uint8_t { idle, publishing, hosted, retrying };
[[nodiscard]] std::string_view online_hosting_notice(OnlineHostingPhase phase) noexcept;
[[nodiscard]] std::string_view online_hosting_name(OnlineHostingPhase phase) noexcept;
// Caption of a failure dialog on the lobby screen. An online game uses the staging header's text (host or join),
// never the LAN lobby title.
[[nodiscard]] std::string_view lobby_failure_caption(bool online, bool host) noexcept;

// What a failed service call means to the player. Classified from the diagnostic code only, so the
// text can never carry a password, a code or an address.
enum class OnlineFailure : std::uint8_t {
    other,
    invalid,
    access,
    busy,
    already_in_room,
    unavailable,
    full,
    wrong_password,
    cooldown,
    removed,
    timeout,
    duplicate_name,
    password_locked,
};
[[nodiscard]] OnlineFailure classify_online_failure(std::string_view diagnostic_code) noexcept;
[[nodiscard]] std::string_view online_failure_text(OnlineFailure failure) noexcept;
// Build refusals retain their code and bounded identity detail; service errors keep curated text.
[[nodiscard]] std::string online_failure_message(std::string_view diagnostic_code, std::string_view detail);
// A wrong password and a cooldown leave the prompt open so the player can type again.
[[nodiscard]] bool online_failure_keeps_prompt(OnlineFailure failure) noexcept;
[[nodiscard]] std::string_view online_list_notice(bool service_failed, std::size_t rooms) noexcept;
[[nodiscard]] std::string_view online_chat_closed_notice() noexcept;
// The online browser's room-less chat (#3758). idle: not in use (a fixture, no name yet, or a room is joined or hosted);
// connecting: opening or reopening; active: chat can be sent; unavailable: the service predates the channel.
enum class OnlineMenuChat : std::uint8_t { idle, connecting, active, unavailable };
// What the chat window says when the player types a line while the channel cannot carry it; empty while it is active.
[[nodiscard]] std::string_view online_menu_chat_notice(OnlineMenuChat state) noexcept;

// The password prompt of a join: the room it is for and the last refusal it shows.
struct OnlinePasswordPrompt {
    std::string game;
    std::string room;
    std::string error;
    bool waiting{}; // an attempt is in flight: no second submit
    bool running{}; // a started game: the password goes with the request to its host
    friend bool operator==(const OnlinePasswordPrompt&, const OnlinePasswordPrompt&) = default;
};
// What a password edit sends: cut to the edit box's limit, never trimmed (spaces are part of it).
[[nodiscard]] std::string clamp_room_password(std::string_view typed);
[[nodiscard]] bool can_submit_password(const OnlinePasswordPrompt& prompt, std::string_view typed) noexcept;

// One join at a time. Cancellation and switches invalidate every result from the old generation.
class LobbyJoinSelection {
public:
    [[nodiscard]] LobbySourceKind source() const noexcept { return source_; }
    [[nodiscard]] const std::optional<LobbyJoinTarget>& target() const noexcept { return target_; }
    [[nodiscard]] const std::optional<LobbyAttemptId>& attempt() const noexcept { return attempt_; }
    void select_source(LobbySourceKind source);
    void cancel();
    [[nodiscard]] std::optional<LobbyAttemptId> begin(LobbyJoinTarget target);
    [[nodiscard]] bool complete(LobbyAttemptId attempt);
private:
    LobbySourceKind source_{LobbySourceKind::lan};
    std::uint64_t generation_{};
    std::optional<LobbyJoinTarget> target_;
    std::optional<LobbyAttemptId> attempt_;
};

// Private online has no public discovery or global chat. Each operation is nonblocking and
// completions retain the caller's attempt ID, including when cancellation raced with delivery.
// Every begin yields one result unless cancelled before completion; overlapping requests yield busy.
class OnlineLobbySource {
public:
    virtual ~OnlineLobbySource() = default;
    [[nodiscard]] virtual std::string service() const = 0;
    virtual void begin_join(LobbyAttemptId attempt, const OnlineInvitationTarget& target) = 0;
    virtual void cancel(LobbyAttemptId attempt) = 0;
    virtual void pump() = 0;
    [[nodiscard]] virtual std::vector<OnlineJoinResult> take_results() = 0;
};

// The filter dialog (IDD_LOBBY_GAME_LIST_FILTER_DIALOG): game type, minimum and maximum players,
// maximum ping. An unset field does not filter; "Clear filters" unsets all four. The player limits
// compare a game's slot count; a ping limit hides a game whose ping is unknown.
struct LobbyFilter {
    std::optional<std::string> game_type;
    std::optional<std::uint32_t> min_players;
    std::optional<std::uint32_t> max_players;
    std::optional<std::uint32_t> max_ping_ms;

    [[nodiscard]] bool active() const noexcept;
    [[nodiscard]] bool matches(const LobbyGame& game) const noexcept;
    void clear() noexcept { *this = LobbyFilter{}; }
};

// The sort buttons above the list. The direction a repeated press gives is not traced: every press
// sorts ascending (unverified, docs/ui/menu-screens.md).
enum class LobbySort : std::uint8_t { game_name, game_type, players, map_name, ping, host };

// The games the list shows: filtered, then sorted by the key with ties by name then address.
[[nodiscard]] std::vector<LobbyGame> arrange_games(std::span<const LobbyGame> games, const LobbyFilter& filter,
                                                   LobbySort sort);

// The cell texts of one list row, in the retail column order: name, type, players, map, ping.
struct LobbyRowText {
    std::string name;
    std::string type; // the key; the viewer resolves it
    std::string players;
    std::string map;
    std::string ping;
};
[[nodiscard]] LobbyRowText lobby_row_text(const LobbyGame& game);
// "In progress, 2 free seats": what the widest column says first about a running game.
[[nodiscard]] std::string running_game_text(std::uint32_t free_seats);
// The online list's cells; the view draws the lock for a passworded room.
[[nodiscard]] LobbyRowText online_row_text(const LobbyGame& game);

// The checks Join runs on the selected game, in retail's order. `key` is the text key the chat
// list shows in red; `literal` is our own English text for a reason retail does not have.
enum class JoinCheck : std::uint8_t {
    ok,
    none_selected,
    version_mismatch,
    game_full,
    name_not_unique,
    password_unsupported,
};
struct JoinVerdict {
    JoinCheck check{JoinCheck::ok};
    std::string key;
    std::string literal;
    [[nodiscard]] bool ok() const noexcept { return check == JoinCheck::ok; }
};
// `password_supported` is true for the online list, where a passworded game asks for its password.
[[nodiscard]] JoinVerdict check_join(const LobbyGame* selected, std::string_view local_name,
                                     bool password_supported = false);

// ---- Chat (lobby and staging) ----

enum class ChatKind : std::uint8_t { normal, error, notice };
struct ChatLine {
    ChatKind kind{ChatKind::normal};
    std::string text;
    std::string sender;
};

// A bounded chat list: the oldest line drops when the history is full.
class ChatLog {
public:
    explicit ChatLog(std::size_t capacity = lan_chat_history) : capacity_(capacity == 0 ? 1 : capacity) {}
    void add(ChatKind kind, std::string text, std::string sender = {});
    [[nodiscard]] const std::vector<ChatLine>& lines() const noexcept { return lines_; }
    // Lines ever added, never reduced: line i of lines() is number total() - lines().size() + i, so a
    // view that has drawn up to a total knows which lines are new even once the log is full.
    [[nodiscard]] std::size_t total() const noexcept { return total_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    void clear() { lines_.clear(); }

private:
    std::size_t capacity_;
    std::size_t total_{};
    std::vector<ChatLine> lines_;
};

// A staging status that carries a running counter ("(12 s)", "Initial grace remaining: 9 s") changes every second; the
// chat must not take a line per change. Two status texts are the same line when they differ only in their counters.
inline constexpr std::uint64_t lan_status_chat_repeat_ms = 30'000;
// Each counter becomes one '#' (a seconds count "12 s", the done part of "N of M"): the form two status texts are compared
// by. Every other number (error codes, seat numbers) stays, so different messages never merge.
[[nodiscard]] std::string status_counter_stem(std::string_view status);
enum class StatusChatPost : std::uint8_t { none, first, repeat };
// Call note() whenever the shown status text changes. A new line posts at once (`first`); the same line with new
// numbers posts again (`repeat`) only when the screen does not show it in place and lan_status_chat_repeat_ms passed
// since the last post. An empty status ends the line, so its next start posts again.
class StatusChatThrottle {
public:
    [[nodiscard]] StatusChatPost note(std::string_view status, std::uint64_t now_ms, bool shown_in_place);
    void reset() { stem_.clear(); posted_ms_ = 0; }

private:
    std::string stem_;
    std::uint64_t posted_ms_{};
};

// A line the player sends: trimmed and cut to the edit box's limit; empty sends nothing.
[[nodiscard]] std::optional<std::string> chat_line_to_send(std::string_view typed);
// The local name the player committed: trimmed and cut to the edit box's limit; empty keeps the old one.
[[nodiscard]] std::string clamp_player_name(std::string_view typed);

// ---- Game source (the seam the lobby's discovery plugs into) ----

// Where a player is, as a source announces and lists it.
enum class LobbyPlace : std::uint8_t { lobby, hosting, joining };
enum class LobbyChatScope : std::uint8_t { lobby, game };

// What the local player announces about itself: the lobby sends it whenever it changes.
struct LobbyPresence {
    LobbyPlace place{LobbyPlace::lobby};
    std::string name;
    std::uint32_t colour{};
    // hosting: the game's name; joining: the name of the game being joined.
    std::string game;
    // hosting only:
    std::string map;
    std::string game_type;
    std::uint16_t tcp_port{};
    std::uint32_t max_players{2};
    // hosting only: the seats the host has admitted, itself included; 0 = not announced (#8853).
    std::uint32_t players{};
    // hosting only: the seats that are not open (humans, AI, closed); 0 = not announced (#4576).
    std::uint32_t filled{};
    bool passworded{};
    // The host left the staging for the battle: the game is no longer joinable.
    bool locked{};

    friend bool operator==(const LobbyPresence&, const LobbyPresence&) = default;
};

// A remote player the source knows.
struct LobbyPlayer {
    std::uint64_t id{};
    std::string name;
    std::uint32_t colour{};
    LobbyPlace place{LobbyPlace::lobby};
    std::string game;
};

// A chat line that arrived from another player.
struct LobbyChatMessage {
    LobbyChatScope scope{LobbyChatScope::lobby};
    std::string game; // the staging the line belongs to when the scope is game
    std::string name;
    std::string text;
};

// What the lobby reads games, players and chat from, and tells its own presence and chat to. The
// game list is its only discovery: the lobby also joins a typed address without one (direct
// connect). `pump` runs once per frame on the screen's thread and never blocks.
class LobbyGameSource {
public:
    virtual ~LobbyGameSource() = default;

    virtual void announce(const LobbyPresence& presence) = 0;
    virtual void send_chat(LobbyChatScope scope, const std::string& game, const std::string& name,
                           const std::string& text) = 0;
    // False when a local source cannot accept the line (for example its rate limit). The edit
    // keeps the draft and no local echo is added. Existing sources accept through send_chat.
    [[nodiscard]] virtual bool try_send_chat(LobbyChatScope scope, const std::string& game,
                                             const std::string& name, const std::string& text) {
        send_chat(scope, game, name, text);
        return true;
    }
    // Reads what arrived and drops the stale; true when the games or players changed.
    [[nodiscard]] virtual bool pump() = 0;
    // The joinable games (a game whose host locked it for the battle is not listed).
    [[nodiscard]] virtual std::vector<LobbyGame> games() const = 0;
    [[nodiscard]] virtual std::vector<LobbyPlayer> players() const = 0;
    // The remote players currently joining the named game, oldest first.
    [[nodiscard]] virtual std::vector<LobbyPlayer> joining(const std::string& game) const = 0;
    // Chat lines received since the last call, oldest first.
    [[nodiscard]] virtual std::vector<LobbyChatMessage> take_chat() = 0;
};

// A source with a fixed list, for presentation fixtures and tests: it lists what it was given,
// delivers queued chat once, and remembers what the lobby announced and sent.
class FixedLobbySource final : public LobbyGameSource {
public:
    FixedLobbySource() = default;
    FixedLobbySource(std::vector<LobbyGame> games, std::vector<LobbyPlayer> players)
        : games_(std::move(games)), players_(std::move(players)) {}

    void queue_chat(LobbyChatMessage message) { incoming_.push_back(std::move(message)); }
    [[nodiscard]] const LobbyPresence& announced() const noexcept { return announced_; }
    [[nodiscard]] const std::vector<LobbyChatMessage>& sent() const noexcept { return sent_; }

    void announce(const LobbyPresence& presence) override { announced_ = presence; }
    void send_chat(LobbyChatScope scope, const std::string& game, const std::string& name,
                   const std::string& text) override {
        sent_.push_back({scope, game, name, text});
    }
    [[nodiscard]] bool pump() override;
    [[nodiscard]] std::vector<LobbyGame> games() const override { return games_; }
    [[nodiscard]] std::vector<LobbyPlayer> players() const override { return players_; }
    [[nodiscard]] std::vector<LobbyPlayer> joining(const std::string& game) const override;
    [[nodiscard]] std::vector<LobbyChatMessage> take_chat() override;

private:
    std::vector<LobbyGame> games_;
    std::vector<LobbyPlayer> players_;
    std::vector<LobbyChatMessage> incoming_;
    std::vector<LobbyChatMessage> sent_;
    LobbyPresence announced_;
    bool first_pump_{true};
};

// ---- Host options (MNU-27) ----

// Counts on each shared human side, largest first; zero means that side is unused.
using HumanTeamSplit = std::array<std::uint32_t, 3>;
[[nodiscard]] std::vector<HumanTeamSplit> human_team_splits(std::uint32_t humans, std::uint32_t owner_rows);
// Keep the number of sides when possible, then the closest proportions. Co-op stays co-op.
[[nodiscard]] HumanTeamSplit closest_human_team_split(std::span<const HumanTeamSplit> choices,
    HumanTeamSplit previous);
[[nodiscard]] std::string human_team_split_text(HumanTeamSplit split);

struct HostOptions {
    std::string game_name;
    std::string game_type; // the chosen game type key
    std::string password;  // disabled in this build: always empty
};
// A host game needs a name (the dialog refocuses the name edit when it is empty); the name is cut
// to the edit box's limit.
[[nodiscard]] std::optional<std::string> clean_game_name(std::string_view typed);
// Why a skirmish room cannot open, empty when it can. `seats`: the player rows of the largest usable map, 0 without one
// (a mod can ship no usable map). A room needs two players.
[[nodiscard]] std::string_view skirmish_room_refusal(std::size_t seats) noexcept;

// ---- Staging (MNU-28) ----

// The staging rows are the dialog's player gadgets: IDC_PLAYER_NAME_0, _1, ... counted from zero
// without a gap. The count comes from the dialog the data supplies, never from a constant here.
[[nodiscard]] std::size_t staging_row_count(std::span<const std::string> gadget_ids);

// A Galactic Conquest room has one row per faction of the selected campaign, but the dialog draws only as many as it has
// player gadgets (a mod's dialog may author four where retail has nine). What decides which rows are drawn.
struct GalacticRowFacts {
    bool human{};    // the room plans a player on the row
    bool playable{}; // the row may be switched to a player
    bool neutral{};  // never drawn
};
// The campaign rows in display order, one entry per drawn dialog row (at most `capacity`). When every row fits, the
// campaign's own order is kept as it is. Otherwise neutral rows are dropped and the planned players come first, then
// the rows a player could still take, then the AI rows, each group in campaign order, so a player's row is never the
// one that is cut. When rows are cut, the last dialog row is kept free for the "+N AI factions" line
// (galactic_hidden_rows_line) unless that would cut a planned player. Each entry is an index into `rows`.
[[nodiscard]] std::vector<std::size_t> galactic_row_order(std::span<const GalacticRowFacts> rows, std::size_t capacity);
// The line that stands for the factions `order` does not draw (D8, #8071): "+3 AI factions" for rows that stay AI, "+2 more
// factions" when a planned player's row is among them. Empty when every row that can be seated is drawn.
[[nodiscard]] std::string galactic_hidden_rows_line(std::span<const GalacticRowFacts> rows, std::span<const std::size_t> order);
// #11138: where the galactic room's rows go when a slot holds several humans, who are listed one cell each, one below the
// other. `authored_top` is the y of every row place of the dialog, `box` the height of one row's controls, `humans` the
// human count of each drawn row place (0 or 1 is one cell). Every human gets a cell: the rows under a stack move down, and
// when the places are not enough, every row and cell shrinks alike so the last one ends where the dialog's last row does.
struct GalacticRowStack final {
    float scale{1.0F};             // of every row's controls (1: as authored)
    float step{};                  // from one stacked cell to the next
    std::vector<float> top;        // y of each drawn row place's first cell
    std::vector<std::size_t> cells; // cells of each drawn row place
};
[[nodiscard]] GalacticRowStack galactic_row_stack(std::span<const float> authored_top, float box, std::span<const std::size_t> humans);
// DEV-53: a galactic row hides its Colour and Team boxes. Name and Faction take the space, half each: Faction moves right as
// Name grows, and ends where the Team box ends (`team_end`; no value: the dialog has no Team box, only the Colour width is
// shared). All values are the loaded dialog's own, so a mod's layout is followed.
struct RowBox final {
    float x{};
    float width{};
};
struct GalacticRowColumns final {
    RowBox name;
    RowBox faction;
};
[[nodiscard]] GalacticRowColumns galactic_row_columns(RowBox name, RowBox faction, float colour_width, std::optional<float> team_end) noexcept;
// What a box of `room` width shows for a player name and the note behind it (`notes`: the same note from its longest to its
// shortest form, at least one): the whole name with the longest note that fits, and only when none fits the name cut with an
// ellipsis in front of the shortest note, so the note is never the part that is cut. `width` measures UTF-8 text in the box's
// font. At least one character of the name stays, so a note wider than the box is still too wide.
struct FittedName final {
    std::string text;
    bool whole{}; // the name was not cut
};
template <class Notes, class Width>
[[nodiscard]] FittedName fit_name_and_note(const std::string& name, const Notes& notes, const float room, Width&& width) {
    std::string shortest;
    for (const std::string& note : notes) {
        if (width(name + note) <= room) return {name + note, true};
        shortest = note;
    }
    const std::string cut = "\xE2\x80\xA6" + shortest;
    std::string head = name;
    while (width(head + cut) > room) {
        std::size_t last = head.size();
        while (last > 0 && (static_cast<unsigned char>(head[--last]) & 0xC0U) == 0x80U) {} // the start of the last character
        if (last == 0) break;
        head.resize(last);
    }
    return {head + cut, false};
}
// The campaign row drawn on dialog row `slot` (an index into the rows `order` was made from), or nothing past the drawn rows.
[[nodiscard]] std::optional<std::size_t> galactic_row_at(std::span<const std::size_t> order, std::size_t slot) noexcept;
// The player ID of the campaign row drawn on dialog row `slot` (`players` holds each campaign row's ID): what a dialog
// row's buttons act on, since a dialog row is no longer its campaign row's position.
[[nodiscard]] std::optional<std::uint32_t> galactic_slot_player(std::span<const std::size_t> order,
                                                                 std::span<const std::uint32_t> players, std::size_t slot) noexcept;

enum class RowKind : std::uint8_t { none, open, human, ai, closed = none };

// One row as the staging shows it. `faction` is a faction id of the loaded data; `team` and
// `colour` are the row's picks (team absent: unassigned).
struct StagingRow {
    RowKind kind{RowKind::none};
    std::string name;
    std::string faction;
    std::optional<std::uint32_t> team;
    std::uint32_t colour{};
    bool accepted{};
    bool local{};

    [[nodiscard]] bool occupied() const noexcept { return kind == RowKind::human || kind == RowKind::ai; }
};

enum class StartCheck : std::uint8_t {
    ok,
    no_map,
    min_players,
    not_enough_teams,
    mismatched_factions,
    map_not_available,
};
struct StartVerdict {
    StartCheck check{StartCheck::ok};
    // The key the red chat line shows (empty for ok and no_map: no line).
    std::string key;
    [[nodiscard]] bool ok() const noexcept { return check == StartCheck::ok; }
};

// The host's Start checks, in retail's order: a map is listed, at least two humans are in the
// game, then the teams (two or more assigned teams, one faction per team). AI rows count as
// players for the teams, not for the human minimum.
[[nodiscard]] StartVerdict check_host_start(std::span<const StagingRow> rows, bool map_listed,
    std::size_t human_seats = 0); // zero counts one-seat-per-owner rows
// The joiner's Accept checks: the map is available here, then the same team checks.
[[nodiscard]] StartVerdict check_client_accept(std::span<const StagingRow> rows, bool map_available);

// The host's Start button is enabled while at least two humans are in the game and every human
// has accepted. The host's own row counts as accepted.
[[nodiscard]] bool host_start_enabled(std::span<const StagingRow> rows, std::size_t human_seats = 0);

// The number of rows a map of this capacity shows; rows past it are hidden.
[[nodiscard]] std::size_t visible_staging_rows(std::size_t map_capacity, std::size_t dialog_rows) noexcept;

} // namespace eawr::presentation::ui
