#pragma once

#include "eawr/data/xml.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <cstdint>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::vfs { class Vfs; }

// The in-match player roster of a multiplayer skirmish battle: a small always-on strip and the detail panel a
// press of TOGGLE_PLAYER_LIST opens. Engine-free: the row model (who is listed, in what order, with which
// facts) and the layered definition file `Data/XML/RevisedMpRoster.xml`. Drawing lives in the tactical HUD.
//
// Project design, not a retail-authored list (design: roster = the production-tray element family). Everything
// here is a display filter: the allies-only credits column hides numbers every peer already holds; nothing is
// sent, saved or replayed, and nothing in this file reads the simulation back.
namespace eawr::presentation::ui::mp_roster {

inline constexpr std::string_view layout_path = "Data/XML/RevisedMpRoster.xml";

// What the match session knows about one seat (names and lobby choices come from the room, `departed` is durable).
// A seat with no player in the snapshot is a bystander (listed with a [Spec] tag).
struct SeatInfo final {
    sim::tactical::PlayerId player{};
    std::string name;     // empty: no room lobby named the seat
    std::string faction;  // lobby faction name; empty when unknown
    std::uint32_t team{}; // lobby team, used only when the snapshot does not carry the player
    bool local{};
    bool departed{};
    std::optional<double> rtt_ms; // unknown stays unknown: the display says "--"
    bool spectator{};     // a bystander seat: not a player in the battle
    friend bool operator==(const SeatInfo&, const SeatInfo&) = default;
};

enum class Link : std::uint8_t { connected, departed };

struct Row final {
    sim::tactical::PlayerId player{};
    std::string name;     // empty when the room gave none (the HUD words "Player N" from the text table)
    std::string faction;
    sim::tactical::TeamId team{};
    bool has_team{};      // false for a bystander and for a seat the snapshot does not know
    bool local{};
    bool ally{};          // allied from the local player's perspective (including the local row)
    bool spectator{};
    bool eliminated{};
    Link link{Link::connected};
    std::optional<double> ping_ms;       // nullopt: unknown
    std::optional<std::int64_t> credits; // only for allies, only in skirmish (display filter)
    std::optional<std::array<std::uint8_t, 3>> colour;
    bool host{};
    bool ai{};
    std::uint32_t seat_id{}; // campaign seat identity, zero when unavailable
    friend bool operator==(const Row&, const Row&) = default;
};

// The battle start is the authoritative faction assignment for each tactical player.
// Lobby selections may be absent or stale by the time the battle is running.
template <class Players>
void apply_start_factions(std::span<Row> rows, const Players& players) {
    for (auto& row : rows)
        if (!row.spectator) for (const auto& player : players)
            if (player.lobby && player.player.player_id == row.player && !player.faction.empty()) {
                row.faction = player.faction;
                break;
            }
}

// The snapshot-side facts the model reads. The caller owns the spans for the duration of the call.
struct Input final {
    std::span<const SeatInfo> seats;
    sim::tactical::SnapshotRelations players;
    std::span<const sim::tactical::EconomyView> economy;
    std::span<const sim::tactical::PlayerId> eliminated; // players with nothing left standing, ascending
    sim::tactical::PlayerId local{};
    bool show_allied_credits{true}; // skirmish yes; a galaxy map passes false (credits stay hidden there)
};

// Rows in display order: the local team first, then the other teams by team id, then bystanders; inside a team
// the local player first, then ascending player id. Enemy credits are never put in a row.
[[nodiscard]] std::vector<Row> build_rows(const Input& input);

// Players with no standing instance in the snapshot, or an intentional quit, ascending: the roster's "eliminated" mark. Neutral players
// are never listed. A snapshot with no instances at all names nobody (the battle has not been populated yet).
// Derived from the published snapshot, so it matches what every peer sees; it is a presentation mark, not the
// victory rule.
[[nodiscard]] std::vector<sim::tactical::PlayerId> eliminated_players(const sim::tactical::TacticalSnapshot& snapshot);

// The rows the roster draws: the first `max_rows` of the display order (the local player's team leads, so the local row is never cut).
[[nodiscard]] std::vector<Row> limit_rows(std::vector<Row> rows, std::size_t max_rows);

// `text` cut at a UTF-8 character boundary so that `measure.width(result)` (its width in the caller's unit) is at most `width`;
// a cut text ends in "..." only when at least one character fits with it, else it is as many characters as fit. Empty when not even one character fits.
class TextMeasure {
public:
    virtual ~TextMeasure() = default;
    [[nodiscard]] virtual double width(std::string_view text) const = 0;
};
[[nodiscard]] std::string fit_text(std::string_view text, double width, const TextMeasure& measure);

// --- The layered definition (docs/ui/mp-match-hud.md, "roster") ---------------------------------------------------

struct Candidate final {
    std::string anchor;  // `viewport` or `team_dock`
    std::string side;    // inside_top_left ... inside_bottom_right, or above/below/left/right of the anchor
    double x{}, y{};
    friend bool operator==(const Candidate&, const Candidate&) = default;
};

// An omitted element takes the built-in value named here (these are our own presentation choices, not retail values).
struct Layout final {
    bool enabled_by_default{true};
    std::string entry_template{"b_Create_00"};
    std::string header_template{"Text_Tech_Level"};
    double entry_scale{1.2}, header_scale{1.2}; // scale the tray template's authored point size (a roster is read, not pressed)
    double row_gap{2}, panel_padding{6}, frame_width{3};
    double strip_width{240}, panel_width{560}; // reference units, before the shell scale
    std::size_t max_rows{8};
    // Shares of the inner width, left to right: strip = name | state; panel = name | faction | team | link | credits.
    // Our own presentation choices (not retail values); a mod gives a long localized name more room here.
    std::vector<double> strip_columns{0.52, 0.48};
    std::vector<double> panel_columns{0.26, 0.26, 0.12, 0.14, 0.22};
    std::string back_component;                // empty: the entry template's own frame art
    std::vector<Candidate> strip{{"team_dock", "left", -6, 0}, {"viewport", "inside_top_right", -6, 60}};
    std::vector<Candidate> panel{{"team_dock", "left", -6, 0}, {"viewport", "inside_top_right", -6, 60}};
    // The galaxy map's Players list (a multiplayer campaign): the same frame and text, placed below the leader portrait buttons.
    // Faction lines count as rows there. Our own presentation choices, not retail values.
    std::size_t galaxy_max_rows{16};
    std::vector<Candidate> galaxy{{"viewport", "inside_top_right", -6, 88}};
    friend bool operator==(const Layout&, const Layout&) = default;
};

struct Box final {
    double x{}, y{}, width{}, height{};
    friend bool operator==(const Box&, const Box&) = default;
};
// Everything outside the list itself that decides where it goes: a list whose inputs are unchanged stays where it is.
struct PlacementInputs final {
    double viewport_width{}, viewport_height{};
    std::vector<std::optional<Box>> anchors; // one per candidate: its anchor's box; nothing for `viewport` and for an anchor not on screen
    friend bool operator==(const PlacementInputs&, const PlacementInputs&) = default;
};
struct Placement final {
    double x{}, y{};
    std::size_t candidate{}; // the index of the candidate that was used
};
// The first candidate whose box of `width` x `height` lies inside the viewport; a candidate whose anchor is not on screen is
// passed over. `scale` turns the authored offsets into pixels. Nothing when no candidate fits.
[[nodiscard]] std::optional<Placement> place_list(std::span<const Candidate> candidates, const PlacementInputs& inputs,
    double width, double height, double scale);

// The warning for a list of `lines` rows of which only `max_rows` are drawn; empty when all of them are.
[[nodiscard]] std::string cut_rows_warning(std::size_t lines, std::size_t max_rows);

struct Parsed final {
    std::optional<Layout> value;
    std::string error;
};
[[nodiscard]] Parsed parse_layout(const data::XmlDocument& document);

struct Loaded final {
    std::optional<Layout> value;
    bool invalid{};
    std::string first_error;
};
// Layers lowest first; a valid file replaces what is below it whole, an invalid one is skipped and reported once.
// No file in any layer: no definition, so no roster.
[[nodiscard]] Loaded load_layout(const vfs::Vfs& files);

} // namespace eawr::presentation::ui::mp_roster
