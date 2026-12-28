// The in-match roster model (allies filter, spectator tag, eliminated, departed, ping, row order) and its layered
// definition file. Synthetic data only; no game data.

#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui_test_support.hpp"
#include "../support/runtime_path.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace fs = std::filesystem;
namespace roster = presentation::ui::mp_roster;
namespace tactical = sim::tactical;
using test::ui::expect;

fs::path scratch_root() {
    static const auto root = fs::temp_directory_path()
        / ("eawr-mp-roster-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    return root;
}

fs::path write_layer(const std::string& layer, const std::string& text) {
    const auto root = scratch_root() / layer;
    const auto path = root / "XML" / "RevisedMpRoster.xml";
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
    return root;
}

template <typename Use>
void with_layers(const std::vector<fs::path>& roots, Use&& use) {
    std::vector<vfs::MountSpec> mounts;
    for (std::size_t index = 0; index < roots.size(); ++index)
        mounts.push_back({"layer" + std::to_string(index), roots[index], "data", {}});
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the synthetic layers mount");
    if (files) use(files.value());
}

roster::Parsed parse(const std::string& text) {
    roster::Parsed result;
    static int counter{};
    const auto layer = write_layer("single" + std::to_string(++counter), text);
    with_layers({layer}, [&](const vfs::Vfs& files) {
        const auto document = data::load_document(files, "Data/XML/RevisedMpRoster.xml");
        expect(bool(document), "the synthetic file is well formed XML");
        if (document) result = roster::parse_layout(document.value());
    });
    return result;
}

// Four seats: players 1+2 on team 7 (1 is local), 3 on team 9, a bystander. Player 5 is neutral and has no seat.
struct Fixture {
    std::array<roster::SeatInfo, 4> seats{};
    std::array<tactical::SnapshotPlayer, 4> players{};
    std::array<tactical::EconomyView, 4> economy{};
    Fixture() {
        for (std::size_t i = 0; i < 3; ++i) {
            seats[i].player = static_cast<tactical::PlayerId>(i + 1);
            seats[i].name = "P" + std::to_string(i + 1);
            seats[i].faction = i == 2 ? "EMPIRE" : "REBEL";
        }
        seats[0].local = true;
        seats[1].rtt_ms = 42.0;
        seats[3].spectator = true;
        seats[3].name = "Watcher";
        players[0] = {1, 7, false, false};
        players[1] = {2, 7, false, false};
        players[2] = {3, 9, false, false};
        players[3] = {5, 7, true, false};
        for (std::size_t i = 0; i < 4; ++i) {
            economy[i].player = players[i].player_id;
            economy[i].credits = sim::math::Fixed::from_integer(1000 * static_cast<std::int64_t>(i + 1)).value();
        }
    }
    roster::Input input(std::span<const tactical::PlayerId> eliminated = {}, const bool credits = true) const {
        return {seats, players, economy, eliminated, 1, credits};
    }
};

void test_order_and_teams() {
    Fixture f;
    // Put the enemy first and the local player last in seat order: the model re-orders.
    std::swap(f.seats[0], f.seats[2]);
    const auto rows = roster::build_rows(f.input());
    expect(rows.size() == 4, "every seat is a row");
    expect(rows[0].player == 1 && rows[0].local, "the local player leads the local team");
    expect(rows[1].player == 2 && rows[1].ally, "an ally follows the local player");
    expect(rows[2].player == 3 && !rows[2].ally && rows[2].team == 9, "the other team comes next");
    expect(rows[3].spectator && rows[3].name == "Watcher", "a bystander comes last");
}

void test_allies_credits_filter() {
    Fixture f;
    auto rows = roster::build_rows(f.input());
    const auto credits_of = [&](const tactical::PlayerId player) {
        for (const auto& row : rows) if (row.player == player) return row.credits;
        return std::optional<std::int64_t>{};
    };
    expect(credits_of(1) == 1000, "the local row shows its own credits");
    expect(credits_of(2) == 2000, "an ally's credits are shown");
    expect(!credits_of(3), "an enemy's credits are never put in a row");
    rows = roster::build_rows(f.input({}, false));
    expect(!credits_of(1) && !credits_of(2), "a galaxy map passes no credits at all");
    f.economy[1].credits = sim::math::Fixed::from_integer(1).value();
    rows = roster::build_rows(f.input());
    expect(credits_of(2) == 1, "the credits follow the snapshot");
}

void test_spectator_tag() {
    Fixture f;
    const auto rows = roster::build_rows(f.input());
    const auto& watcher = rows.back();
    expect(watcher.spectator && !watcher.has_team && !watcher.ally && !watcher.credits && !watcher.eliminated,
        "a bystander has no team, no credits and is never an ally");
}

void test_eliminated_departed_and_ping() {
    Fixture f;
    f.seats[1].departed = true;
    const std::array<tactical::PlayerId, 1> out{3};
    const auto rows = roster::build_rows(f.input(out));
    const auto find = [&](const tactical::PlayerId player) -> const roster::Row& {
        for (const auto& row : rows) if (row.player == player) return row;
        return rows.front();
    };
    expect(find(3).eliminated && !find(1).eliminated, "eliminated marks only the listed player");
    expect(find(2).link == roster::Link::departed && !find(2).ping_ms, "a departed seat shows no ping");
    expect(!find(1).ping_ms, "the local seat has no ping");
    f.seats[1].departed = false;
    for (const auto& row : roster::build_rows(f.input()))
        if (row.player == 2) expect(row.ping_ms && *row.ping_ms == 42.0, "a measured ping is carried");
    f.seats[1].rtt_ms.reset();
    for (const auto& row : roster::build_rows(f.input()))
        if (row.player == 2) expect(!row.ping_ms, "an unknown ping stays unknown");
}

void test_names_and_unknown_team() {
    Fixture f;
    f.seats[1].name.clear();
    f.seats[1].player = 9; // the snapshot does not know this player...
    f.seats[1].team = 4;   // ...so the lobby team is used
    for (const auto& row : roster::build_rows(f.input())) if (row.player == 9) {
        expect(row.name.empty(), "a seat the room did not name stays unnamed in the model (the HUD words it)");
        expect(row.has_team && row.team == 4 && !row.ally, "the lobby team stands in for a player the snapshot lacks");
    }
}

// A monospace stand-in for a font: width = characters (UTF-8 continuation bytes do not count).
double chars_in(const std::string_view text) {
    double count{};
    for (const char c : text) if ((static_cast<unsigned char>(c) & 0xC0U) != 0x80U) ++count;
    return count;
}
struct Chars final : roster::TextMeasure {
    double width(const std::string_view text) const override { return chars_in(text); }
};
const Chars chars;
double chars_of(const std::string_view text) { return chars_in(text); }

void test_long_names_stay_in_their_column() {
    const std::string long_name = "Bartholomew-Alexandrovich of the Outer Rim Territories";
    const std::string localized = "Z\xC3\xA4rtlichkeits-Gro\xC3\x9F" "admiral \xE2\x80\x93 K\xC3\xB6nigin der \xC3\x9C" "berw\xC3\xA4ltigung";
    for (const double width : {4.0, 10.0, 18.0, 30.0}) {
        for (const std::string& name : {long_name, localized}) {
            const auto fitted = roster::fit_text(name, width, chars);
            expect(chars_of(fitted) <= width, "a fitted name never exceeds its column");
            expect(fitted.size() <= name.size() + 3, "fitting only cuts");
            const auto last = fitted.empty() ? 0 : static_cast<unsigned char>(fitted.back());
            expect((last & 0xC0U) != 0x80U, "a cut never ends inside a multi-byte character");
        }
    }
    expect(roster::fit_text(long_name, 20.0, chars).ends_with("..."), "a cut name ends in three dots");
    expect(roster::fit_text("Dax", 20.0, chars) == "Dax", "a name that fits is untouched");
    expect(roster::fit_text(long_name, 0.5, chars).empty(), "nothing fits: empty");
    expect(roster::fit_text(long_name, 3.0, chars) == "Bar", "when no character fits with the dots, as many characters as fit (not a bare dots cell)");
    expect(roster::fit_text(long_name, 2.0, chars) == "Ba", "two columns of room: two characters");
    expect(roster::fit_text(long_name, 4.0, chars) == "B...", "one character plus the dots when that fits");
    std::string cut = roster::fit_text(localized, 12.0, chars);
    expect(chars_of(cut) == 12.0 && cut.ends_with("..."), "the localized name is cut at a character boundary with dots");
}

void test_more_rows_than_max_rows() {
    std::vector<roster::SeatInfo> seats(12);
    std::vector<tactical::SnapshotPlayer> players(12);
    std::vector<tactical::EconomyView> economy;
    for (std::size_t i = 0; i < 12; ++i) {
        seats[i].player = static_cast<tactical::PlayerId>(i + 1);
        seats[i].name = "Player" + std::to_string(i + 1);
        players[i] = {static_cast<tactical::PlayerId>(i + 1), static_cast<tactical::TeamId>(i % 2 + 1), false, false};
    }
    seats[7].local = true;
    const auto rows = roster::build_rows({seats, players, economy, {}, 8, true});
    expect(rows.size() == 12, "the model lists every seat");
    const auto shown = roster::limit_rows(rows, 8);
    expect(shown.size() == 8 && shown.front().local && shown.front().player == 8, "the local row leads and survives the cut");
    expect(roster::limit_rows(rows, 20).size() == 12, "no cut under the limit");
    expect(roster::limit_rows(rows, 1).size() == 1, "a limit of one keeps the local row");
}

void test_column_override() {
    const auto defaults = parse("<Revised_Mp_Roster/>");
    expect(defaults.value && defaults.value->strip_columns == std::vector<double>({0.52, 0.48})
        && defaults.value->panel_columns == std::vector<double>({0.26, 0.26, 0.12, 0.14, 0.22}), "the defaults are today's column shares");
    const auto changed = parse("<Revised_Mp_Roster><Strip_Columns>0.7 0.3</Strip_Columns><Panel_Columns>0.4 0.2 0.1 0.1 0.2</Panel_Columns></Revised_Mp_Roster>");
    expect(changed.value && changed.value->strip_columns == std::vector<double>({0.7, 0.3})
        && changed.value->panel_columns == std::vector<double>({0.4, 0.2, 0.1, 0.1, 0.2}), "an override changes the column shares");
    expect(!parse("<Revised_Mp_Roster><Strip_Columns>0.5</Strip_Columns></Revised_Mp_Roster>").value, "a wrong column count is rejected");
    expect(!parse("<Revised_Mp_Roster><Strip_Columns>0.8 0.8</Strip_Columns></Revised_Mp_Roster>").value, "shares above the whole width are rejected");
    expect(!parse("<Revised_Mp_Roster><Panel_Columns>0.2 0.2 0.2 0.2 x</Panel_Columns></Revised_Mp_Roster>").value, "a non-number share is rejected");
}

void test_layout() {
    const auto defaults = parse("<Revised_Mp_Roster/>");
    expect(defaults.value && defaults.value->max_rows == 8 && defaults.value->enabled_by_default, "an empty file takes the defaults");
    const auto full = parse(R"(<Revised_Mp_Roster>
  <Enabled_By_Default>No</Enabled_By_Default><Entry_Template>b_Create_03</Entry_Template><Max_Rows>6</Max_Rows>
  <Strip_Width>180</Strip_Width>
  <Strip><Candidate><Anchor>viewport</Anchor><Side>inside_top_left</Side><Offset>4 5</Offset></Candidate></Strip>
</Revised_Mp_Roster>)");
    expect(full.value && !full.value->enabled_by_default && full.value->entry_template == "b_Create_03" && full.value->max_rows == 6
        && full.value->strip_width == 180 && full.value->strip.size() == 1 && full.value->strip[0].x == 4 && full.value->strip[0].y == 5
        && full.value->panel.size() == 2, "a full file parses and an omitted Panel keeps its default");
    expect(!parse("<Other/>").value, "a wrong root is rejected");
    expect(!parse("<Revised_Mp_Roster><Max_Rows>0</Max_Rows></Revised_Mp_Roster>").value, "Max_Rows below one is rejected");
    expect(!parse("<Revised_Mp_Roster><Entry_Scale>fast</Entry_Scale></Revised_Mp_Roster>").value, "a non-number is rejected");
    expect(!parse("<Revised_Mp_Roster><Strip><Candidate><Anchor>viewport</Anchor><Side>middle</Side><Offset>0 0</Offset></Candidate></Strip></Revised_Mp_Roster>").value,
        "an unknown Side is rejected");
    expect(!parse("<Revised_Mp_Roster><Enabled_By_Default>Maybe</Enabled_By_Default></Revised_Mp_Roster>").value, "a bad flag is rejected");
}

// The galaxy map's Players list reads the same file: its own row limit and candidates, with defaults when the file omits them.
void test_galaxy_list_layout() {
    const auto defaults = parse("<Revised_Mp_Roster/>");
    expect(defaults.value && defaults.value->galaxy_max_rows == 16 && defaults.value->galaxy.size() == 1
            && defaults.value->galaxy[0].anchor == "viewport" && defaults.value->galaxy[0].side == "inside_top_right",
        "an omitted Galaxy takes the built-in top-right candidate and 16 rows");
    const auto changed = parse(R"(<Revised_Mp_Roster><Galaxy_Max_Rows>10</Galaxy_Max_Rows>
  <Galaxy><Candidate><Anchor>viewport</Anchor><Side>inside_top_left</Side><Offset>3 4</Offset></Candidate></Galaxy></Revised_Mp_Roster>)");
    expect(changed.value && changed.value->galaxy_max_rows == 10 && changed.value->galaxy.size() == 1 && changed.value->galaxy[0].side == "inside_top_left"
            && changed.value->galaxy[0].x == 3 && changed.value->galaxy[0].y == 4 && changed.value->max_rows == 8,
        "a file sets the galaxy limit and candidates without touching the skirmish ones");
    expect(!parse("<Revised_Mp_Roster><Galaxy_Max_Rows>0</Galaxy_Max_Rows></Revised_Mp_Roster>").value, "Galaxy_Max_Rows below one is rejected");
    expect(!parse("<Revised_Mp_Roster><Galaxy_Max_Rows>65</Galaxy_Max_Rows></Revised_Mp_Roster>").value, "Galaxy_Max_Rows above 64 is rejected");
    expect(!parse("<Revised_Mp_Roster><Galaxy><Candidate><Anchor>viewport</Anchor><Side>middle</Side><Offset>0 0</Offset></Candidate></Galaxy></Revised_Mp_Roster>").value,
        "an unknown Galaxy Side is rejected");
}

void test_layers() {
    const auto lower = write_layer("lower", "<Revised_Mp_Roster><Max_Rows>4</Max_Rows></Revised_Mp_Roster>");
    const auto broken = write_layer("broken", "<Revised_Mp_Roster><Max_Rows>99999</Max_Rows></Revised_Mp_Roster>");
    const auto replacing = write_layer("replacing", "<Revised_Mp_Roster><Row_Gap>9</Row_Gap></Revised_Mp_Roster>");
    const auto none_root = scratch_root() / "none";
    fs::create_directories(none_root / "XML");
    std::ofstream(none_root / "XML" / "Other.xml") << "<Other/>";
    with_layers({none_root}, [](const vfs::Vfs& files) {
        const auto result = roster::load_layout(files);
        expect(!result.value && !result.invalid, "no file in any layer: no roster and nothing to report");
    });
    with_layers({broken, lower}, [](const vfs::Vfs& files) {
        const auto result = roster::load_layout(files);
        expect(result.value && result.value->max_rows == 4 && result.invalid, "an invalid higher file keeps the valid lower one and is reported");
    });
    with_layers({replacing, lower}, [](const vfs::Vfs& files) {
        const auto result = roster::load_layout(files);
        expect(result.value && result.value->row_gap == 9 && result.value->max_rows == 8 && !result.invalid,
            "a valid higher file replaces the lower one whole");
    });
}

void test_the_shipped_file() {
    const auto directory = testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tools/revised_build_tray",
        EAWR_SOURCE_DIR "/tools/revised_build_tray");
    const std::array mounts{vfs::MountSpec{"project", directory, "data/xml", {}}};
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the shipped roster file mounts without game data");
    if (!files) return;
    const auto result = roster::load_layout(files.value());
    expect(result.value && !result.invalid, "the shipped file is valid");
    auto expected = roster::Layout{};
    expected.back_component = "skirmish_upgrade"; // the shipped file names the research dock's panel frame as the back art
    expect(result.value && *result.value == expected, "the shipped file states the built-in defaults plus its Back_Component");
}

// #10006: the full Players panel stands beside the research dock, not over it, and follows it.
void test_the_panel_stays_off_the_research_dock() {
    const auto candidates = roster::Layout{}.panel;
    const roster::Box dock{1500, 80, 90, 400};
    const double width = 420, height = 160;
    const auto at = [&](const double viewport_width, std::optional<roster::Box> shown) {
        roster::PlacementInputs inputs{viewport_width, 900, {}};
        for (const auto& candidate : candidates)
            inputs.anchors.push_back(candidate.anchor == "team_dock" ? shown : std::nullopt);
        return std::pair{inputs, roster::place_list(candidates, inputs, width, height, 1.0)};
    };
    const auto overlaps = [&](const roster::Placement& place, const roster::Box& other) {
        return place.x < other.x + other.width && other.x < place.x + width && place.y < other.y + other.height && other.y < place.y + height;
    };
    const auto [with_dock, beside] = at(1600, dock);
    expect(beside && !overlaps(*beside, dock) && beside->x == 1500 - width - 6 && beside->y == 80, "the panel stands left of a shown dock");
    const auto [no_dock, corner] = at(1600, std::nullopt);
    expect(corner && corner->x == 1600 - width - 6 && corner->y == 60, "without the dock the panel takes the top right corner");
    const roster::Box moved{1400, 120, 90, 400};
    const auto [with_moved, followed] = at(1600, moved);
    expect(followed && !overlaps(*followed, moved) && followed->x == 1400 - width - 6 && followed->y == 120, "the panel follows a dock that moved");
    expect(with_dock != no_dock && with_dock != with_moved && with_dock == at(1600, dock).first,
        "a dock that appears or moves changes the placement inputs, an unchanged one does not");
    const auto [narrow, fallback] = at(500, roster::Box{400, 80, 90, 400});
    expect(fallback && candidates[fallback->candidate].anchor == "viewport" && fallback->x == 500 - width - 6, "no room beside the dock: the corner");
    expect(!at(300, std::nullopt).second, "a panel wider than the window has no place");
}

void test_place_sides() {
    const roster::Box anchor{200, 200, 100, 50};
    const auto at = [&](const char* side) {
        const std::array one{roster::Candidate{"team_dock", side, 1, 2}};
        const auto placed = roster::place_list(one, {1000, 1000, {anchor}}, 40, 20, 2.0);
        return placed ? std::pair{placed->x - 2, placed->y - 4} : std::pair{-1.0, -1.0};
    };
    expect(at("left") == std::pair{160.0, 200.0} && at("right") == std::pair{300.0, 200.0}, "left and right of the anchor");
    expect(at("above") == std::pair{260.0, 180.0} && at("below") == std::pair{260.0, 250.0}, "above and below, right-aligned");
    expect(at("inside_top_left") == std::pair{200.0, 200.0} && at("inside_top_right") == std::pair{260.0, 200.0}, "the inner top corners");
    expect(at("inside_bottom_left") == std::pair{200.0, 230.0} && at("inside_bottom_right") == std::pair{260.0, 230.0}, "the inner bottom corners");
}

void test_cut_rows_warning() {
    expect(roster::cut_rows_warning(16, 16).empty() && roster::cut_rows_warning(0, 16).empty(), "a list that fits warns of nothing");
    expect(roster::cut_rows_warning(19, 16) == "The Players list draws 16 of 19 rows: 3 left out by Galaxy_Max_Rows", "a cut list says how many rows are missing");
}

void test_compact_widths() {
    using eawr::presentation::ui::CompactPlayerRow;
    std::array<CompactPlayerRow, 2> rows{};
    rows[0].columns = {"Ada", "", "Team 1", "You", ""};
    rows[1].columns = {"Longer name", "Faction", "Team 2", "", ""};
    const auto measure = [](const std::string& value) { return static_cast<float>(value.size()); };
    auto widths = eawr::presentation::ui::compact_player_widths(std::span<const CompactPlayerRow>(rows), measure);
    expect(widths[0] == 11 && widths[1] == 7 && widths[4] == 0, "columns fit the longest content and omit absent ping");
    rows[1].columns[4] = "42 ms";
    widths = eawr::presentation::ui::compact_player_widths(std::span<const CompactPlayerRow>(rows), measure);
    expect(widths[4] == 5, "a measured ping creates only its content width");
}

void test_start_factions() {
    struct Player { tactical::Player player{}; std::string faction; bool lobby{}; };
    std::vector<roster::Row> rows(4);
    rows[0].player = 1; rows[1].player = 2; rows[2].player = 3;
    rows[3].player = 1; rows[3].spectator = true;
    rows[1].faction = "stale";
    std::vector<Player> start(2);
    start[0].player.player_id = 1; start[0].faction = "FactionA"; start[0].lobby = true;
    start[1].player.player_id = 2; start[1].faction = "FactionB"; start[1].lobby = true;
    start.push_back({}); start.back().player.player_id = 3; start.back().faction = "Neutral";
    roster::apply_start_factions(rows, start);
    expect(rows[0].faction == "FactionA" && rows[1].faction == "FactionB" && rows[2].faction.empty() && rows[3].faction.empty(),
        "battle start supplies human factions by player and leaves unknown seats and spectators alone");
}

void test_battle_visibility() {
    namespace ui = eawr::presentation::ui;
    expect(!ui::player_roster_available(false, false, true), "single-player space and land have no match roster");
    expect(ui::player_roster_available(true, false, true), "multiplayer skirmish space and land allow the roster");
    expect(ui::player_roster_available(false, true, true), "multiplayer campaign space and land allow the roster");
    expect(!ui::player_roster_available(true, false, false), "a missing skin disables the roster");
    auto view = ui::PlayerRosterView::hidden;
    view = ui::advance_player_roster(view, 1, false);
    expect(view == ui::PlayerRosterView::full, "a skirmish's first press opens the full list");
    view = ui::advance_player_roster(view, 1, false);
    expect(view == ui::PlayerRosterView::compact, "a skirmish's second press opens the compact list");
    view = ui::advance_player_roster(view, 1, false);
    expect(view == ui::PlayerRosterView::hidden, "a skirmish's third press hides the list");
    view = ui::advance_player_roster(ui::PlayerRosterView::hidden, 3, false);
    expect(view == ui::PlayerRosterView::hidden, "three presses seen at once make one full turn");
    // MPR-07: a campaign battle has one layout, the compact one, and no second state.
    view = ui::advance_player_roster(ui::PlayerRosterView::hidden, 1, true);
    expect(view == ui::PlayerRosterView::compact, "a campaign battle's first press opens the compact list");
    view = ui::advance_player_roster(view, 1, true);
    expect(view == ui::PlayerRosterView::hidden, "a campaign battle's second press hides the list");
    view = ui::advance_player_roster(ui::PlayerRosterView::hidden, 2, true);
    expect(view == ui::PlayerRosterView::hidden, "two presses seen at once make one full turn");
    view = ui::advance_player_roster(ui::PlayerRosterView::hidden, 3, true);
    expect(view == ui::PlayerRosterView::compact, "three presses seen at once leave the compact list");
    for (const auto presses : {1U, 2U, 3U, 4U, 5U})
        expect(ui::advance_player_roster(ui::PlayerRosterView::hidden, presses, true) != ui::PlayerRosterView::full,
            "a campaign battle never shows the full list");
}

} // namespace

int main() {
    test_order_and_teams();
    test_allies_credits_filter();
    test_spectator_tag();
    test_eliminated_departed_and_ping();
    test_names_and_unknown_team();
    test_long_names_stay_in_their_column();
    test_more_rows_than_max_rows();
    test_column_override();
    test_layout();
    test_galaxy_list_layout();
    test_layers();
    test_the_shipped_file();
    test_the_panel_stays_off_the_research_dock();
    test_place_sides();
    test_cut_rows_warning();
    test_compact_widths();
    test_battle_visibility();
    test_start_factions();
    eawr::testing::remove_temp_directory(scratch_root());
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " mp roster check(s) failed\n";
        return 1;
    }
    std::cout << "mp roster: all checks passed\n";
    return 0;
}
