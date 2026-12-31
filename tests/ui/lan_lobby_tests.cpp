// The LAN screens' model (MNU-26 to MNU-29, docs/ui/menu-screens.md): the game list's filter and
// sort, the row texts, the join checks and their order, the chat and edit-box limits, the host
// options, the staging row count read from the dialog's gadgets and the start and accept checks.

#include "eawr/presentation/ui/lan_lobby.hpp"
#include "ui_test_support.hpp"
#include "online_lobby_fixture.hpp"
#include "../../apps/viewer/src/lobby_retry.hpp"
#include "../../apps/viewer/src/coop_campaign_tab.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace ui = eawr::presentation::ui;

void expect(const bool condition, const std::string& message) { eawr::test::ui::expect(condition, message.c_str()); }

void acceptance_lobby_retries() {
    using Retry = eawr::presentation::godot_backend::LobbyRetry;
    using namespace std::chrono_literals;
    Retry ready, start;
    const auto now = Retry::Clock::time_point{};
    expect(ready.attempt(10, now), "first ready request is immediate");
    for (int frame = 0; frame < 1000; ++frame)
        expect(!ready.attempt(10, now + 4s), "pending ready is independent of render rate");
    expect(ready.attempt(10, now + 5s), "transient refusal can retry after cooldown");
    expect(!ready.attempt(10, now + 5s), "retry is sent only once at its deadline");
    expect(ready.attempt(10, now + 10s) && !ready.attempt(10, now + 300s),
           "persistent refusal exhausts the per-revision budget");
    expect(ready.attempt(11, now + 301s), "new revision restores the retry budget");
    expect(!ready.attempt(11, now + 302s) && ready.attempt(12, now + 302s),
           "revision change permits immediate readiness after options change");
    expect(start.attempt(12, now + 302s) && !start.attempt(12, now + 303s)
               && start.attempt(12, now + 307s),
           "start has an independent bounded retry after transient refusal");
}

ui::LobbyGame game(std::string name, std::string map, std::string type, std::uint32_t players, std::uint32_t max,
                   std::uint32_t ping) {
    ui::LobbyGame value;
    value.name = std::move(name);
    value.map = std::move(map);
    value.game_type = std::move(type);
    value.address = "10.0.0." + std::to_string(players + max + ping % 7) + ":47624";
    value.players = players;
    value.max_players = max;
    value.ping_ms = ping;
    return value;
}

std::vector<ui::LobbyGame> sample() {
    return {game("Bravo", "Kessel", "TEXT_TYPE_B", 1, 4, 30), game("Alpha", "Endor", "TEXT_TYPE_A", 2, 2, 0),
            game("Charlie", "Corellia", "TEXT_TYPE_A", 1, 8, 120)};
}

std::vector<std::string> names(const std::vector<ui::LobbyGame>& games) {
    std::vector<std::string> out;
    for (const ui::LobbyGame& value : games) out.push_back(value.name);
    return out;
}

void list_and_sort() {
    const std::vector<ui::LobbyGame> games = sample();
    const auto by = [&](const ui::LobbySort sort) { return names(ui::arrange_games(games, {}, sort)); };
    expect((by(ui::LobbySort::game_name) == std::vector<std::string>{"Alpha", "Bravo", "Charlie"}),
           "MNU-26: sorts by game name");
    expect((by(ui::LobbySort::map_name) == std::vector<std::string>{"Charlie", "Alpha", "Bravo"}),
           "MNU-26: sorts by map name");
    expect((by(ui::LobbySort::game_type) == std::vector<std::string>{"Alpha", "Charlie", "Bravo"}),
           "MNU-26: sorts by game type, ties by name");
    expect((by(ui::LobbySort::players) == std::vector<std::string>{"Bravo", "Charlie", "Alpha"}),
           "MNU-26: sorts by player count, ties by name");
    expect((by(ui::LobbySort::ping) == std::vector<std::string>{"Alpha", "Bravo", "Charlie"}),
           "MNU-26: sorts by ping");
}

void filtering() {
    const std::vector<ui::LobbyGame> games = sample();
    ui::LobbyFilter filter;
    expect(!filter.active() && ui::arrange_games(games, filter, ui::LobbySort::game_name).size() == 3,
           "an empty filter shows every game");
    filter.game_type = "TEXT_TYPE_A";
    expect((names(ui::arrange_games(games, filter, ui::LobbySort::game_name)) == std::vector<std::string>{"Alpha", "Charlie"}),
           "the game type filter keeps that type");
    filter.min_players = 4;
    expect((names(ui::arrange_games(games, filter, ui::LobbySort::game_name)) == std::vector<std::string>{"Charlie"}),
           "the minimum players filter keeps games with that many slots or more, then the type filter applies");
    filter.clear();
    filter.min_players = 4;
    expect((names(ui::arrange_games(games, filter, ui::LobbySort::game_name)) == std::vector<std::string>{"Bravo", "Charlie"}),
           "the minimum players filter compares the slot count");
    filter.clear();
    filter.max_players = 4;
    expect((names(ui::arrange_games(games, filter, ui::LobbySort::game_name)) == std::vector<std::string>{"Alpha", "Bravo"}),
           "the maximum players filter keeps games with at most that many slots");
    filter.clear();
    filter.max_ping_ms = 50;
    expect((names(ui::arrange_games(games, filter, ui::LobbySort::game_name)) == std::vector<std::string>{"Bravo"}),
           "the maximum ping filter drops slower games and games with an unknown ping");
    filter.clear();
    expect(!filter.active(), "Clear filters unsets all four");
}

void row_text() {
    ui::LobbyGame value = game("Bravo", "Kessel", "TEXT_TYPE_B", 1, 4, 30);
    ui::LobbyRowText row = ui::lobby_row_text(value);
    expect(row.name == "Bravo" && row.players == "1/4" && row.map == "Kessel" && row.ping == "30ms"
               && row.type == "TEXT_TYPE_B",
           "MNU-26: a row shows name, type, players as n/max, map and ping in ms");
    value.ping_ms = 0;
    expect(ui::lobby_row_text(value).ping == "?", "MNU-26: an unknown ping shows as a question mark");
}

// #4576: AI and closed seats are taken, the bracket counts the humans, and the open seats decide who can join.
void open_seats() {
    const auto seats = [](std::uint32_t humans, std::uint32_t filled, std::uint32_t total) {
        ui::LobbyGame value = game("Room", "Endor", "TEXT_TYPE_A", humans, total, 10);
        value.filled = filled;
        return value;
    };
    const ui::LobbyGame full = seats(2, 4, 4), open = seats(2, 2, 4);
    expect(ui::lobby_row_text(full).players == "4 (2P)/4" && full.open() == 0
               && ui::check_join(&full, "Me").check == ui::JoinCheck::game_full,
           "two humans and two AI of four show 4 (2P)/4 and the room is full");
    expect(ui::lobby_row_text(open).players == "2 (2P)/4" && open.open() == 2 && ui::check_join(&open, "Me").ok(),
           "two humans and two open seats show 2 (2P)/4 and the room is joinable");
    ui::LobbyFilter filter;
    filter.max_players = 3;
    expect(!filter.matches(open) && !filter.matches(full), "the maximum players filter compares all seats");
    filter.max_players = 4;
    expect(filter.matches(open) && filter.matches(full), "the maximum players filter ignores how many seats are filled");
    ui::LobbyGame more_ai = seats(1, 3, 4);
    more_ai.name = "A";
    expect((names(ui::arrange_games(std::vector<ui::LobbyGame>{more_ai, open}, {}, ui::LobbySort::players))
               == std::vector<std::string>{"Room", "A"}), "the players column sorts by the filled seats it shows first");
}

void join_checks() {
    using Check = ui::JoinCheck;
    expect(ui::check_join(nullptr, "Me").check == Check::none_selected
               && ui::check_join(nullptr, "Me").key == "TEXT_LAN_LOBBY_SELECT_GAME_FIRST",
           "MNU-26: join with no game selected says to select one first");
    ui::LobbyGame value = game("Alpha", "Endor", "TEXT_TYPE_A", 1, 4, 10);
    expect(ui::check_join(&value, "Me").ok(), "a joinable game passes");
    value.version_matches = false;
    value.players = value.max_players;
    expect(ui::check_join(&value, "Me").check == Check::version_mismatch
               && ui::check_join(&value, "Me").key == "TEXT_VERSION_MISMATCH",
           "MNU-26: a version mismatch is reported before a full game");
    value.version_matches = true;
    expect(ui::check_join(&value, "Me").check == Check::game_full && ui::check_join(&value, "Me").key == "TEXT_GAME_FULL",
           "MNU-26: a full game is refused");
    value.players = 2;
    value.player_names = {"someone", "ME"};
    expect(ui::check_join(&value, "me").check == Check::name_not_unique
               && ui::check_join(&value, "me").key == "TEXT_PLAYER_NAME_NOT_UNIQUE",
           "MNU-26: the player name must be unique in the game, compared without case");
    value.player_names.clear();
    value.passworded = true;
    const ui::JoinVerdict locked = ui::check_join(&value, "Me");
    expect(locked.check == Check::password_unsupported && locked.key.empty() && !locked.literal.empty(),
           "a passworded game is refused with our own reason (decision D-b)");
}

void chat_and_names() {
    expect(!ui::chat_line_to_send("   ").has_value(), "an empty chat line sends nothing");
    expect(ui::chat_line_to_send("  hello ") == std::optional<std::string>("hello"), "a chat line is trimmed");
    expect(ui::chat_line_to_send(std::string(300, 'x'))->size() == ui::lan_chat_max, "a chat line is cut to 128 characters");
    expect(ui::clamp_player_name(std::string(50, 'n')).size() == ui::lan_name_max, "a player name is cut to 20 characters");
    expect(ui::clamp_player_name("   ").empty(), "an empty name stays empty so the caller keeps the old one");
    // A multi-byte character is never split at the cut.
    std::string wide(19, 'a');
    wide += "\xC3\xA9"; // two bytes straddling the 20 limit
    expect(ui::clamp_player_name(wide).size() == 19, "the cut does not split a UTF-8 sequence");

    ui::ChatLog log(3);
    for (int index = 0; index < 5; ++index) log.add(ui::ChatKind::normal, "line " + std::to_string(index));
    expect(log.lines().size() == 3 && log.lines().front().text == "line 2", "the chat history drops the oldest lines");
    // The total never drops: a full log still tells a view which lines are new.
    expect(log.total() == 5 && log.lines().size() == 3 && log.capacity() == 3, "the chat total counts every line added");
    log.add(ui::ChatKind::error, "red");
    expect(log.total() == 6 && log.lines().size() == 3 && log.lines().front().text == "line 3",
           "a full log keeps counting while it drops its oldest line");
    expect(log.lines().back().kind == ui::ChatKind::error, "a line keeps its kind");
}

void host_options() {
    expect(!ui::clean_game_name("  ").has_value(), "MNU-27: a host game needs a name");
    expect(ui::clean_game_name(std::string(40, 'g'))->size() == ui::lan_game_name_max,
           "MNU-27: the game name is cut to 24 characters");
    expect(ui::clean_game_name(" Fleet night ") == std::optional<std::string>("Fleet night"), "the game name is trimmed");
    for (const std::size_t seats : {0U, 1U})
        expect(ui::skirmish_room_refusal(seats).starts_with("No map for two or more players"), "a room without a map for two players names the cause");
    expect(ui::skirmish_room_refusal(2).empty() && ui::skirmish_room_refusal(8).empty(), "a map for two players opens the room");
}

std::vector<ui::StagingRow> rows(std::initializer_list<ui::StagingRow> value) { return value; }

ui::StagingRow human(std::uint32_t team, std::string faction, bool local, bool accepted) {
    ui::StagingRow row;
    row.kind = ui::RowKind::human;
    row.team = team;
    row.faction = std::move(faction);
    row.local = local;
    row.accepted = accepted;
    return row;
}

ui::StagingRow computer(std::uint32_t team, std::string faction) {
    ui::StagingRow row;
    row.kind = ui::RowKind::ai;
    row.team = team;
    row.faction = std::move(faction);
    return row;
}

void human_team_choices() {
    using Split = ui::HumanTeamSplit;
    for (std::uint32_t humans = 2; humans <= 9; ++humans) {
        for (std::uint32_t rows = 0; rows <= 3; ++rows) {
            const auto choices = ui::human_team_splits(humans, rows);
            std::set<Split> expected;
            for (std::uint32_t a = 1; a <= humans; ++a)
                for (std::uint32_t b = 0; b <= a; ++b)
                    for (std::uint32_t c = 0; c <= b; ++c)
                        if (a + b + c == humans && 1U + (b > 0 ? 1U : 0U) + (c > 0 ? 1U : 0U) <= rows)
                            expected.insert({a, b, c});
            expect(std::set<Split>(choices.begin(), choices.end()) == expected,
                "human counts enumerate every permitted descending split");
            expect(choices.size() == expected.size(), "each split appears once");
            if (!choices.empty()) expect(choices.front() == Split{humans, 0, 0}, "co-op is first");
            for (const auto split : choices) {
                expect(split[0] >= split[1] && split[1] >= split[2], "largest side first");
                expect(ui::closest_human_team_split(choices, split) == split, "unchanged split stays selected");
            }
        }
    }
    expect(ui::human_team_splits(1, 3).empty() && ui::human_team_splits(10, 3).empty(), "human count limits");
    expect(ui::human_team_split_text({9, 0, 0}) == "Co-op vs AI"
        && ui::human_team_split_text({3, 2, 0}) == "3 vs 2"
        && ui::human_team_split_text({2, 2, 1}) == "2 vs 2 vs 1", "compact team labels");
    expect(ui::closest_human_team_split(ui::human_team_splits(9, 3), {3, 2, 0}) == Split{5, 4, 0},
        "count changes keep the closest proportions and two sides");
    expect(ui::closest_human_team_split(ui::human_team_splits(4, 3), {2, 2, 1}) == Split{2, 1, 1},
        "count changes retain three sides when possible");
    expect(ui::closest_human_team_split(ui::human_team_splits(2, 3), {3, 3, 3}) == Split{1, 1, 0},
        "a smaller count drops a side only when necessary");
    expect(ui::closest_human_team_split(ui::human_team_splits(5, 1), {3, 2, 0}) == Split{5, 0, 0},
        "map row changes select the closest valid split");
    expect(ui::closest_human_team_split(ui::human_team_splits(9, 3), {2, 0, 0}) == Split{9, 0, 0},
        "co-op remains co-op");
    expect(ui::closest_human_team_split(ui::human_team_splits(5, 3), {2, 3, 0}) == Split{3, 2, 0},
        "a previous owner permutation maps to the canonical choice");
    expect(ui::closest_human_team_split({}, {2, 0, 0}) == Split{}, "no choices has no split");
}

void staging_rows() {
    std::vector<std::string> ids;
    for (int index = 0; index < 9; ++index) ids.push_back("IDC_PLAYER_NAME_" + std::to_string(index));
    ids.push_back("IDC_PLAYER_FACTION_0");
    ids.push_back("IDC_PLAYER_NAME_X");
    expect(ui::staging_row_count(ids) == 9, "MNU-28: nine name gadgets give nine rows");
    ids.erase(ids.begin() + 4);
    expect(ui::staging_row_count(ids) == 4, "the count stops at the first missing row");
    std::vector<std::string> modded;
    for (int index = 0; index < 12; ++index) modded.push_back("IDC_PLAYER_NAME_" + std::to_string(index));
    expect(ui::staging_row_count(modded) == 12, "a mod's dialog with twelve rows gives twelve");
    expect(ui::staging_row_count({}) == 0, "no row gadgets give no rows");
    expect(ui::visible_staging_rows(6, 9) == 6 && ui::visible_staging_rows(12, 9) == 9,
           "a map shows its capacity, at most the dialog's rows");
}

// A campaign with more factions than the dialog has rows (a mod's dialog draws four): the player's row must be drawn.
void galactic_row_order() {
    using Facts = ui::GalacticRowFacts;
    // `count` factions in campaign order; `neutral` is a hidden row; `starter` is the one planned player.
    const auto campaign = [](const std::size_t count, const std::size_t starter, const std::size_t neutral) {
        std::vector<Facts> rows(count);
        for (std::size_t index = 0; index < count; ++index) rows[index] = {index == starter, index == starter, index == neutral};
        return rows;
    };
    using Order = std::vector<std::size_t>;
    expect(ui::galactic_row_order(campaign(4, 0, 3), 4) == (Order{0, 1, 2, 3}),
           "four factions on a four-row dialog keep the campaign order, the neutral row in its slot");
    expect(ui::galactic_row_order(campaign(4, 2, 3), 9) == (Order{0, 1, 2, 3}), "a roomy dialog never reorders");
    expect(ui::galactic_row_order(campaign(13, 0, 3), 4) == (Order{0, 1, 2}),
           "thirteen factions, starter first: the starter stays on top, the neutral row is skipped, the last row is kept for the line");
    const auto late = ui::galactic_row_order(campaign(13, 7, 3), 4);
    expect(late == (Order{7, 0, 1}), "a starter at index 7 is drawn first, then the campaign's first AI rows");
    expect(ui::galactic_row_order(campaign(13, 7, 3), 9) == (Order{7, 0, 1, 2, 4, 5, 6, 8}),
           "thirteen factions on a nine-row dialog: the player first, the neutral row never, the ninth row is the line");
    expect(ui::galactic_row_order(campaign(13, 12, 3), 1) == (Order{12}), "a one-row dialog draws the player");
    auto two = campaign(13, 9, 3);
    two[5].human = true; two[5].playable = true; two[8].playable = true;
    expect(ui::galactic_row_order(two, 4) == (Order{5, 9, 8}), "players, then rows a player could take, then AI rows");
    // A dialog row's buttons act on the campaign row drawn there: slot 0 holds campaign row 7, whose player ID is 8.
    std::vector<std::uint32_t> players;
    for (std::uint32_t player = 1; player <= 13; ++player) players.push_back(player);
    expect(ui::galactic_slot_player(late, players, 0) == 8U && ui::galactic_slot_player(late, players, 1) == 1U
            && ui::galactic_slot_player(late, players, 2) == 2U,
           "the kick button of a dialog row names the player of the campaign row drawn there, not row + 1");
    expect(!ui::galactic_slot_player(late, players, 3) && !ui::galactic_row_at(late, 3) && ui::galactic_row_at(late, 0) == 7U,
           "a dialog row past the drawn ones names no row");
    expect(ui::galactic_row_order({}, 4).empty() && ui::galactic_row_order(campaign(13, 7, 3), 0).empty(), "no rows or no capacity draws nothing");
}

// D8 (#8071): the room shows a row for every playable faction of the campaign, up to the dialog's rows; what the dialog has no
// row for is named by one line on the row after the last drawn one.
void galactic_rows_for_every_faction() {
    using Facts = ui::GalacticRowFacts;
    using Order = std::vector<std::size_t>;
    // `humans` planned rows, `players` playable rows in all, `ai` AI-only rows, then a neutral row.
    const auto campaign = [](const std::size_t humans, const std::size_t players, const std::size_t ai) {
        std::vector<Facts> rows;
        for (std::size_t index = 0; index < players; ++index) rows.push_back({index < humans, true, false});
        for (std::size_t index = 0; index < ai; ++index) rows.push_back({false, false, false});
        rows.push_back({false, false, true});
        return rows;
    };
    const auto draw = [](const std::vector<Facts>& rows, const std::size_t capacity) {
        const auto order = ui::galactic_row_order(rows, capacity);
        return std::make_pair(order, ui::galactic_hidden_rows_line(rows, order));
    };
    // Stock shape: three playable factions and a neutral one, on the retail dialog's nine rows: every row shown, no line.
    {
        const auto [order, line] = draw(campaign(1, 3, 0), 9);
        expect(order == (Order{0, 1, 2, 3}) && line.empty(), "the stock three factions fit the dialog: every row is drawn, no line");
    }
    // The made-up eight-faction campaign: eight planned humans fill eight rows, one AI faction fits the ninth row.
    {
        const auto [order, line] = draw(campaign(8, 8, 1), 9);
        expect(order == (Order{0, 1, 2, 3, 4, 5, 6, 7, 8}) && line.empty(), "eight players and an AI faction fit nine dialog rows");
    }
    // More factions than rows: the players first, the AI rows next, the line takes the last row.
    {
        const auto rows = campaign(8, 8, 3);
        const auto [order, line] = draw(rows, 9);
        expect(order == (Order{0, 1, 2, 3, 4, 5, 6, 7}) && line == "+3 AI factions", "eight players and three more AI factions: the line names the three");
        const auto [few, few_line] = draw(campaign(1, 3, 6), 4);
        expect(few == (Order{0, 1, 2}) && few_line == "+6 AI factions", "a four-row dialog: the player, the AI rows that fit, and the line");
        expect(ui::galactic_hidden_rows_line(campaign(1, 1, 2), Order{0, 1}) == "+1 AI faction", "one hidden row is singular");
    }
    // A dialog too small for its players never hides a player behind the line: the line then says rows are missing.
    {
        const auto rows = campaign(5, 5, 2);
        const auto [order, line] = draw(rows, 4);
        expect(order == (Order{0, 1, 2, 3}) && line == "+3 more factions", "five players on four rows: all rows are players, the line counts the rest");
    }
    // The neutral row is never counted.
    expect(ui::galactic_hidden_rows_line(campaign(1, 2, 0), Order{0, 1}).empty(), "a neutral row is no hidden faction");
    // The room plans at most net::galactic_lobby_human_row_limit human rows for the dialog: as many as the dialog has rows when
    // every faction fits, one fewer when rows are cut (that row is the line). Whatever the dialog, every planned player is drawn
    // and, whenever a row is hidden, the line has a row of its own (the number the net test pins: nine drawn factions on four
    // dialog rows allow three human rows).
    for (const std::size_t drawn : {3U, 9U, 13U}) {
        for (std::size_t capacity = 2; capacity <= 12; ++capacity) {
            const std::size_t limit = drawn > capacity ? capacity - 1U : capacity;
            const std::size_t humans = std::min<std::size_t>(limit, std::min<std::size_t>(drawn, 8U));
            const auto rows = campaign(humans, drawn, 0);
            const auto order = ui::galactic_row_order(rows, capacity);
            const auto line = ui::galactic_hidden_rows_line(rows, order);
            const std::string where = std::to_string(drawn) + " factions on " + std::to_string(capacity) + " rows, " + std::to_string(humans) + " players";
            std::size_t drawn_humans{};
            for (const auto index : order) drawn_humans += rows[index].human ? 1U : 0U;
            expect(drawn_humans == humans, "every planned player has a drawn row: " + where);
            expect(line.empty() || order.size() + 1U <= capacity, "a hidden row is named by a line that has a row of its own: " + where);
        }
    }
    expect(draw(campaign(3, 9, 0), 4).first == (Order{0, 1, 2}) && draw(campaign(3, 9, 0), 4).second == "+6 AI factions",
        "nine factions on four rows, three players: the players and the line, as the room's limit allows");
}

void start_checks() {
    using Check = ui::StartCheck;
    const auto two_teams = rows({human(0, "A", true, true), human(1, "B", false, true)});
    expect(ui::check_host_start(two_teams, true).ok(), "two humans on two teams may start");
    expect(ui::check_host_start(two_teams, false).check == Check::no_map && ui::check_host_start(two_teams, false).key.empty(),
           "MNU-28: no listed map starts nothing and says nothing");

    const auto alone = rows({human(0, "A", true, true), computer(1, "B")});
    const ui::StartVerdict few = ui::check_host_start(alone, true);
    expect(few.check == Check::min_players && few.key == "TEXT_LAN_HOST_MIN_PLAYERS",
           "MNU-28: one human with an AI is below the two-player minimum, which counts humans");
    for (const auto seats : {2U, 3U, 4U, 8U, 9U}) {
        expect(ui::check_host_start(alone, true, seats).ok(), "shared seats may start one coop owner against AI");
        expect(ui::host_start_enabled(alone, seats), "shared coop seats enable Start after the transport barrier");
    }
    expect(!ui::check_host_start(alone, true, 10).ok() && !ui::host_start_enabled(alone, 10),
        "a tenth human seat is refused");
    expect(!ui::check_host_start(rows({human(0, "A", true, true), computer(0, "A")}), true, 8).ok(),
        "shared coop seats still require an opposing AI team");

    const auto one_team = rows({human(0, "A", true, true), human(0, "A", false, true)});
    const ui::StartVerdict teams = ui::check_host_start(one_team, true);
    expect(teams.check == Check::not_enough_teams && teams.key == "TEXT_LAN_HOST_NOT_ENOUGH_TEAMS",
           "MNU-28: one assigned team is not enough");

    ui::StagingRow unassigned = human(0, "B", false, true);
    unassigned.team.reset();
    expect(ui::check_host_start(rows({human(0, "A", true, true), unassigned}), true).check == Check::not_enough_teams,
           "WSS-17: an unassigned team does not count");

    const auto mixed = rows({human(0, "A", true, true), human(0, "B", false, true), computer(1, "A")});
    const ui::StartVerdict factions = ui::check_host_start(mixed, true);
    expect(factions.check == Check::mismatched_factions && factions.key == "TEXT_LAN_HOST_MISMATCHED_FACTIONS",
           "WSS-18: teammates on one team must share a faction");

    const auto with_ai = rows({human(0, "A", true, true), human(1, "B", false, true), computer(1, "B")});
    expect(ui::check_host_start(with_ai, true).ok(), "AI rows on a team with one faction pass");

    const ui::StartVerdict missing = ui::check_client_accept(two_teams, false);
    expect(missing.check == Check::map_not_available && missing.key == "TEXT_MAP_NOT_AVAILABLE_TO_PLAY",
           "MNU-28: a joiner without the map cannot accept");
    expect(ui::check_client_accept(two_teams, true).ok() && ui::check_client_accept(one_team, true).check == Check::not_enough_teams,
           "the joiner's accept runs the same team checks");
}

void start_enabled() {
    expect(!ui::host_start_enabled(rows({human(0, "A", true, true)})), "MNU-28: Start waits for a second human");
    expect(!ui::host_start_enabled(rows({human(0, "A", true, true), human(1, "B", false, false)})),
           "MNU-28: Start waits until the joiner has accepted");
    expect(ui::host_start_enabled(rows({human(0, "A", true, false), human(1, "B", false, true)})),
           "MNU-28: Start enables once every joiner accepted; the host's own row needs no accept");
    const auto three = rows({human(0, "Mod_A", true, true), human(1, "Mod_B", false, true), human(2, "Mod_C", false, true)});
    expect(ui::check_host_start(three, true, 9).ok() && ui::host_start_enabled(three, 9), "nine seats with three loaded owner teams enable Start");
    auto pending = three; pending.back().accepted = false;
    expect(!ui::host_start_enabled(pending, 9), "third human owner's unready controller disables nine-seat Start");
    expect(!ui::host_start_enabled(rows({computer(0, "A"), computer(1, "B")})), "AI rows alone never enable Start");
}

void fixed_source() {
    ui::FixedLobbySource source(sample(), {{7, "Remy", 3, ui::LobbyPlace::joining, "Alpha"},
                                           {8, "Sol", 1, ui::LobbyPlace::lobby, {}}});
    expect(source.games().size() == 3, "MNU-26: a fixed source lists the games it was given");
    expect(source.players().size() == 2, "MNU-26: a fixed source lists its players");
    expect(source.pump(), "MNU-26: the first pump reports the list as new");
    expect(!source.pump(), "MNU-26: a fixed list does not change again");
    const auto joining = source.joining("Alpha");
    expect(joining.size() == 1 && joining.front().name == "Remy", "MNU-28: the players joining a game are found by game");
    expect(source.joining("Bravo").empty(), "MNU-28: nobody joins another game");

    source.queue_chat({ui::LobbyChatScope::lobby, {}, "Sol", "hello"});
    const auto chat = source.take_chat();
    expect(chat.size() == 1 && chat.front().text == "hello", "MNU-26: queued chat is delivered");
    expect(source.take_chat().empty(), "MNU-26: chat is delivered once");

    ui::LobbyPresence presence;
    presence.place = ui::LobbyPlace::hosting;
    presence.game = "Fleet night";
    source.announce(presence);
    source.send_chat(ui::LobbyChatScope::game, "Fleet night", "Me", "gl");
    expect(source.announced().game == "Fleet night", "MNU-27: the announced presence is remembered");
    expect(source.sent().size() == 1 && source.sent().front().scope == ui::LobbyChatScope::game,
           "MNU-28: a sent chat line is remembered with its scope");
}

void invitation_targets() {
    const std::string code = "0123456789abcdef0123456789abcdef";
    expect(ui::join_target_source(ui::LanAddressTarget{"example:47624"}) == ui::LobbySourceKind::lan,
           "a direct address stays a LAN target");
    expect(ui::join_target_source(ui::LanDiscoveryTarget{sample().front()}) == ui::LobbySourceKind::lan,
           "a discovery entry stays a LAN target");
    expect(ui::join_target_source(ui::OnlineInvitationTarget{"service", code}) == ui::LobbySourceKind::online,
           "an invitation cannot become a TCP target");
    expect(ui::normalize_invitation_code(" 0123-4567 89AB-CDEF\t0123-4567-89ab-cdef\n") == code,
           "pasted ASCII formatting canonicalizes without changing invitation identity");
    for (const auto& malformed : {std::string{}, code.substr(1), code + "0", "O" + code.substr(1),
                                  "\xEF\xBC\x90" + code.substr(1), "\xC2\xA0" + code}) {
        expect(!ui::normalize_invitation_code(malformed), "malformed/lookalike codes are rejected locally");
    }
    expect(!ui::private_online_empty_notice().empty(), "private online explains invitation-only entry");
}

void online_source_and_isolation() {
    using Status = ui::OnlineJoinStatus;
    const std::string code = "0123456789abcdef0123456789abcdef";
    const std::string expired = "1123456789abcdef0123456789abcdef";
    const std::string consumed = "2123456789abcdef0123456789abcdef";
    const std::string unknown = "3123456789abcdef0123456789abcdef";
    eawr::test::ui::FakeOnlineLobbySource source("private-service");
    source.add_invitation(code);
    source.add_invitation(expired, eawr::test::ui::FixtureInvitationState::expired);
    source.add_invitation(consumed, eawr::test::ui::FixtureInvitationState::consumed);
    ui::LobbyJoinSelection selection;
    expect(!selection.begin(ui::OnlineInvitationTarget{source.service(), code}), "LAN rejects online targets");
    const auto lan = selection.begin(ui::LanDiscoveryTarget{sample().front()});
    expect(lan.has_value(), "LAN selection still accepts discovery targets");
    selection.select_source(ui::LobbySourceKind::online);
    expect(!selection.target() && !selection.complete(*lan), "switch drops the LAN target and its completion");
    expect(!selection.begin(ui::LanAddressTarget{code}), "Online rejects direct addresses even if they look like a code");
    expect(!selection.begin(ui::OnlineInvitationTarget{source.service(), "short"}), "bad input does not start an attempt");
    expect(!selection.begin(ui::OnlineInvitationTarget{{}, code}), "an invitation needs an explicit service");
    const auto attempt = selection.begin(ui::OnlineInvitationTarget{source.service(), code});
    expect(attempt.has_value(), "an online attempt starts");
    expect(!selection.begin(ui::OnlineInvitationTarget{source.service(), expired}), "only one join may run at a time");
    source.begin_join(*attempt, std::get<ui::OnlineInvitationTarget>(*selection.target()));
    source.cancel(*attempt);
    selection.cancel();
    source.pump();
    expect(source.take_results().empty(), "cancel before pairing releases the attempt without consuming its code");

    const auto join = [&](const std::string& invitation, const Status expected) {
        const auto id = selection.begin(ui::OnlineInvitationTarget{source.service(), invitation});
        expect(id.has_value(), "retry starts with a fresh generation");
        source.begin_join(*id, std::get<ui::OnlineInvitationTarget>(*selection.target()));
        expect(source.take_results().empty(), "begin never completes synchronously");
        source.pump();
        const auto results = source.take_results();
        expect(results.size() == 1 && results.front().status == expected && results.front().attempt == *id,
               "fake source returns a typed result bound to the request");
        expect(selection.complete(results.front().attempt), "current result is accepted");
        expect(!selection.complete(results.front().attempt), "a duplicate result is ignored");
        const auto notice = ui::online_join_notice(expected);
        expect(!notice.empty() && notice.find(invitation) == std::string_view::npos,
               "notice never echoes the invitation");
    };
    source.set_trusted(false);
    source.set_access_allowed(false);
    join(code, Status::trust_failed);
    source.set_trusted(true);
    join(code, Status::access_denied);
    source.set_access_allowed(true);
    join(code, Status::paired);
    join(code, Status::unavailable);
    join(expired, Status::unavailable);
    join(consumed, Status::unavailable);
    join(unknown, Status::unavailable);

    source.add_invitation(code);
    const auto old = selection.begin(ui::OnlineInvitationTarget{source.service(), code});
    source.begin_join(*old, std::get<ui::OnlineInvitationTarget>(*selection.target()));
    source.pump(); // Result was queued just before the source switch/cancel.
    source.cancel(*old);
    selection.select_source(ui::LobbySourceKind::lan);
    selection.select_source(ui::LobbySourceKind::online);
    const auto fresh = selection.begin(ui::OnlineInvitationTarget{source.service(), unknown});
    const auto stale = source.take_results();
    expect(stale.size() == 1 && !selection.complete(stale.front().attempt), "switch-away-and-back rejects queued success");
    expect(selection.attempt() == fresh, "stale completion cannot cancel the replacement attempt");
    selection.cancel();
    expect(!selection.complete(*fresh), "cancel rejects a late result while staying in Online");

    const auto wrong_service = selection.begin(ui::OnlineInvitationTarget{"other-service", code});
    source.begin_join(*wrong_service, std::get<ui::OnlineInvitationTarget>(*selection.target()));
    source.pump();
    expect(source.take_results().front().status == Status::not_configured, "codes cannot cross the selected service");

    source.add_invitation(code);
    const ui::LobbyAttemptId first{ui::LobbySourceKind::online, 1000};
    const ui::LobbyAttemptId second{ui::LobbySourceKind::online, 1001};
    source.begin_join(first, {source.service(), code});
    source.begin_join(second, {source.service(), unknown});
    source.pump();
    const auto overlapping = source.take_results();
    expect(overlapping.size() == 2, "two begins without cancellation each yield exactly one result");
    expect(overlapping[0].attempt == second && overlapping[0].status == Status::busy,
           "overlap returns a typed busy result for the second request");
    expect(overlapping[1].attempt == first && overlapping[1].status == Status::paired,
           "overlap preserves the first request and its result");
    source.pump();
    expect(source.take_results().empty(), "neither overlapping request produces a duplicate completion");
}

ui::LobbyGame room(std::string name, std::string host, std::uint32_t players, std::uint32_t max, bool locked) {
    ui::LobbyGame value = game(std::move(name), "Kessel", "TEXT_TYPE_A", players, max, 0);
    value.address = std::string(32, 'a');
    value.player_names = {std::move(host)};
    value.passworded = locked;
    return value;
}

void online_rows_and_paging() {
    using Failure = ui::OnlineFailure;
    const ui::LobbyGame locked = room("Night", "Rex", 3, 9, true);
    const ui::LobbyRowText row = ui::online_row_text(locked);
    expect(row.name == "Night" && row.type == "TEXT_TYPE_A" && row.players == "3/9" && row.map == "Kessel" && row.ping == "?",
           "an online row shows name, game type, occupancy over capacity, map and an unknown ping");
    const ui::LobbyGame measured = game("A", "M", "T", 1, 2, 40);
    expect(ui::online_row_text(measured).type == "T" && ui::online_row_text(measured).ping == "40ms",
           "a room without a host name still shows its game type and a measured ping");

    std::vector<ui::LobbyGame> rooms{room("Zulu", "bravo", 1, 2, false), room("Alpha", "Charlie", 1, 2, false),
                                     room("Mike", "alpha", 1, 2, false)};
    std::vector<std::string> by_host;
    for (const auto& value : ui::arrange_games(rooms, {}, ui::LobbySort::host)) by_host.push_back(value.name);
    expect((by_host == std::vector<std::string>{"Mike", "Zulu", "Alpha"}), "the host column sorts by host name, ignoring case");

    auto page = ui::online_page(0, 5);
    expect(page.page == 0 && page.pages == 1 && page.first == 0 && page.count == 0, "an empty list is one empty page");
    page = ui::online_page(25, 1);
    expect(page.page == 1 && page.pages == 3 && page.first == 10 && page.count == 10, "the middle page has a full page of rooms");
    page = ui::online_page(25, 99);
    expect(page.page == 2 && page.first == 20 && page.count == 5, "a page past the end clamps to the last page");
    page = ui::online_page(10, 1);
    expect(page.pages == 1 && page.page == 0 && page.count == 10, "exactly one page of rooms is one page");
    page = ui::online_page(7, 0, 0);
    expect(page.pages == 7 && page.count == 1, "a zero page size cannot divide by zero");

    expect(ui::check_join(&locked, "Me").check == ui::JoinCheck::password_unsupported, "LAN joins still refuse a passworded game");
    expect(ui::check_join(&locked, "Me", true).ok(), "the online list asks for the password instead of refusing");
    ui::LobbyGame full = locked;
    full.players = full.max_players;
    expect(ui::check_join(&full, "Me", true).check == ui::JoinCheck::game_full, "a full private room is full before it asks for a password");
    // Hot join: a running game says so before its map, and only its free seats decide whether it is full.
    full.running = true; full.free_seats = 2;
    expect(ui::online_row_text(full).map == "In progress, 2 free seats - Kessel", "a running game says how many seats are free");
    expect(ui::check_join(&full, "Me", true).ok(), "a running game with a free seat can be asked");
    full.other_mods = true;
    expect(ui::online_row_text(full).map == "In progress, 2 free seats - other mods - Kessel"
        && ui::lobby_row_text(full).map == ui::online_row_text(full).map && !ui::check_join(&full, "Me", true).ok(),
        "both lists flag incompatible content before a private game asks for a password");
    full.other_mods = false;
    full.free_seats = 1;
    expect(ui::running_game_text(full.free_seats) == "In progress, 1 free seat", "one seat is one seat");
    full.free_seats = 0;
    expect(ui::check_join(&full, "Me", true).check == ui::JoinCheck::game_full, "without one it is full");
    ui::LobbyGame other = locked;
    other.version_matches = false;
    expect(ui::check_join(&other, "Me", true).check == ui::JoinCheck::version_mismatch, "a private room from another build is refused first");
    expect(ui::check_join(&locked, "rex", true).check == ui::JoinCheck::name_not_unique, "the host's name is a taken name online too");

    expect(ui::classify_online_failure("EAWR-NET-1546") == Failure::wrong_password
               && ui::classify_online_failure("EAWR-NET-1547") == Failure::cooldown
               && ui::classify_online_failure("EAWR-NET-1545") == Failure::full
               && ui::classify_online_failure("EAWR-NET-1544") == Failure::unavailable
               && ui::classify_online_failure("EAWR-NET-1553") == Failure::duplicate_name
               && ui::classify_online_failure("EAWR-NET-1548") == Failure::removed
               && ui::classify_online_failure("EAWR-NET-1552") == Failure::timeout
               && ui::classify_online_failure("EAWR-NET-1549") == Failure::busy
               && ui::classify_online_failure("EAWR-NET-1554") == Failure::password_locked,
           "the service diagnostics map to their player-facing meaning");
    for (const char* unknown : {"", "1546", "EAWR-NET-", "EAWR-NET-15460", "EAWR-NET-15x6", "EAWR-NET-1599", "EAWR-LAN-1546"}) {
        expect(ui::classify_online_failure(unknown) == Failure::other, "an unknown or malformed code is not classified");
    }
    expect(ui::online_failure_text(Failure::wrong_password) == "The password was not accepted.", "the wrong-password text is the typed one");
    expect(ui::online_failure_text(Failure::cooldown) == "Too many password attempts. Wait a minute and try again.",
           "the cooldown text is the typed one");
    const std::string build_refusal = ui::online_failure_message("EAWR-NET-1503",
        "Game build identities differ. All players need the same build. Host: foreign-build; yours: local-build.");
    expect(build_refusal.find("EAWR-NET-1503") != std::string::npos
               && build_refusal.find("foreign-build") != std::string::npos
               && build_refusal.find("local-build") != std::string::npos,
           "the browser join-completion presenter retains a typed build refusal and both identities");
    expect(ui::online_failure_message("EAWR-NET-1546", "password=private") == ui::online_failure_text(Failure::wrong_password)
               && ui::online_failure_message("unknown", "backend credentials") == ui::online_failure_text(Failure::other),
           "other completion failures still hide backend detail behind curated text");
    expect(ui::online_failure_message("EAWR-NET-1503", std::string(1024, 'x')).size() == std::string_view("EAWR-NET-1503: ").size() + 512
               && ui::online_failure_message("EAWR-NET-1503", "host\nlocal").find('\n') == std::string::npos,
           "the typed browser refusal has bounded single-line detail");
    expect(ui::online_failure_keeps_prompt(Failure::wrong_password) && ui::online_failure_keeps_prompt(Failure::cooldown)
               && !ui::online_failure_keeps_prompt(Failure::full) && !ui::online_failure_keeps_prompt(Failure::unavailable),
           "only a wrong password or the cooldown keeps the prompt open");
    for (int value = 0; value <= static_cast<int>(Failure::password_locked); ++value) {
        const std::string_view text = ui::online_failure_text(static_cast<Failure>(value));
        expect(!text.empty() && text.find("EAWR") == std::string_view::npos && text.find("0x") == std::string_view::npos,
               "every failure text is curated: no diagnostic id, no address");
    }
    expect(ui::online_list_notice(false, 3).empty() && !ui::online_list_notice(false, 0).empty() && !ui::online_list_notice(true, 3).empty(),
           "the list line explains an empty or unavailable list and stays quiet for rooms");
    expect(!ui::online_chat_closed_notice().empty(), "the chat window says why a line was not sent");
    expect(ui::online_menu_chat_notice(ui::OnlineMenuChat::active).empty()
               && ui::online_menu_chat_notice(ui::OnlineMenuChat::idle) == ui::online_chat_closed_notice()
               && ui::online_menu_chat_notice(ui::OnlineMenuChat::unavailable) == "Lobby chat is not available on this server."
               && !ui::online_menu_chat_notice(ui::OnlineMenuChat::connecting).empty(),
           "the browser's chat window says why a line cannot be sent: connecting, an old service, or no channel");
    expect(ui::online_hosting_notice(ui::OnlineHostingPhase::idle).empty()
               && !ui::online_hosting_notice(ui::OnlineHostingPhase::publishing).empty()
               && ui::online_hosting_notice(ui::OnlineHostingPhase::hosted) == "Your room is listed."
               && !ui::online_hosting_notice(ui::OnlineHostingPhase::retrying).empty()
               && ui::online_hosting_name(ui::OnlineHostingPhase::retrying) == "retrying",
           "the hosting states have their own lines and names");
    expect(ui::lobby_failure_caption(false, true) == "TEXT_LAN_LOBBY_TITLE" && ui::lobby_failure_caption(false, false) == "TEXT_LAN_LOBBY_TITLE"
               && ui::lobby_failure_caption(true, true) == "TEXT_INTERNET_HOST_GAME_TITLE"
               && ui::lobby_failure_caption(true, false) == "TEXT_INTERNET_JOIN_GAME_TITLE",
           "a failure dialog of an online game carries the host or join title, never the LAN lobby's");
}

void online_password_and_codes() {
    expect(ui::clamp_room_password("0123456789abcdefXYZ") == "0123456789abcdef", "a password is cut to the edit box's limit");
    expect(ui::clamp_room_password("  sp ace ") == "  sp ace ", "spaces are part of a password and are not trimmed");
    ui::OnlinePasswordPrompt prompt;
    prompt.game = "Night";
    expect(ui::can_submit_password(prompt, "x") && !ui::can_submit_password(prompt, ""), "an empty password is not sent");
    prompt.waiting = true;
    expect(!ui::can_submit_password(prompt, "x"), "no second submit while an attempt is in flight");

    expect(ui::normalize_short_code(" ab1c\t") == "AB1C", "a typed room code is trimmed and upper-cased");
    for (const char* bad : {"", "abc", "abcde", "ab-c", "ab c", "ab\xC3\xA9", "\xEF\xBC\x90" "bcd"}) {
        expect(!ui::normalize_short_code(bad), "a room code is exactly four ASCII letters or digits");
    }
    ui::LobbyJoinSelection selection;
    selection.select_source(ui::LobbySourceKind::online);
    expect(!selection.begin(ui::OnlineInvitationTarget{"online", "abcde"}), "a five-character code starts no attempt");
    const auto attempt = selection.begin(ui::OnlineInvitationTarget{"online", "ab1c"});
    expect(attempt.has_value() && std::get<ui::OnlineInvitationTarget>(*selection.target()).code == "AB1C",
           "the four-character code field starts an online attempt with the canonical code");
    expect(!selection.begin(ui::OnlineInvitationTarget{"online", "zz99"}), "one join at a time");
    expect(selection.complete(*attempt) && !selection.attempt(), "the answer clears the attempt");
    expect(selection.begin(ui::OnlineInvitationTarget{"online", std::string(32, 'a')}).has_value(), "a listed room id starts an attempt too");
}

void lan_menu_chat_acceptance() {
    ui::FixedLobbySource source;
    expect(source.try_send_chat(ui::LobbyChatScope::lobby, {}, "Me", "hello LAN"),
           "an existing source accepts menu chat through the optional refusal seam");
    expect(source.sent().size() == 1 && source.sent()[0].scope == ui::LobbyChatScope::lobby
               && source.sent()[0].game.empty() && source.sent()[0].text == "hello LAN",
           "LAN menu sends remain room-less and reach the selected source exactly once");
    source.queue_chat({ui::LobbyChatScope::lobby, {}, "Peer", "welcome"});
    expect(source.take_chat().size() == 1 && source.take_chat().empty(), "LAN menu arrivals drain once");
    expect(source.try_send_chat(ui::LobbyChatScope::game, "Room", "Me", "room only")
               && source.sent().back().scope == ui::LobbyChatScope::game && source.sent().back().game == "Room",
           "the same source still separates staging chat by room");
}

void online_chat_state() {
    ui::ChatLog log(3);
    log.add(ui::ChatKind::notice, std::string(ui::online_chat_closed_notice()));
    log.add(ui::ChatKind::normal, "Rex: gl", "Rex");
    log.add(ui::ChatKind::error, std::string(ui::online_failure_text(ui::OnlineFailure::wrong_password)));
    log.add(ui::ChatKind::notice, "Finding game...");
    expect(log.lines().size() == 3 && log.total() == 4 && log.lines().front().sender == "Rex",
           "the online chat window is the same bounded log: the oldest line drops when it is full");
    expect(ui::chat_line_to_send("  hi  ") == "hi" && !ui::chat_line_to_send("   "),
           "an online chat line is trimmed and an empty one is not sent");
    ui::FixedLobbySource source;
    source.send_chat(ui::LobbyChatScope::game, "Night", "Me", "hello");
    expect(source.sent().size() == 1 && source.sent().front().game == "Night", "a room chat line goes to the source with its room");
}

} // namespace

// #6349: hosting a Campaign room waited for the content digest of every mounted mod (a SHA-256 of every file: minutes for a
// large mod the first time, nothing shown). Only Load Game compares a save's mod list, so only it waits for the digests.
void galactic_content_gate_checks() {
    using Gate = ui::GalacticContentGate;
    using Press = ui::GalacticPress;
    // The screen's prefetch asks this one function with the real digest source; a spy shows whether the digests were asked.
    int asked = 0;
    const auto unsettled = [&asked] { ++asked; return false; };
    const auto settled = [&asked] { ++asked; return true; };
    // A fresh host with the campaign list loaded opens at once, with an unsettled digest, and never even asks for the digests.
    expect(ui::galactic_press_gate(true, Press::host, unsettled) == Gate::open, "a fresh host opens with an unsettled mod digest");
    expect(ui::galactic_press_gate(true, Press::host, settled) == Gate::open, "a fresh host opens with settled mod digests");
    expect(asked == 0, "a fresh host does not ask for the mod digests at all");
    // Nothing opens before the campaign list is in, for either press, and the digests are not asked before then.
    expect(ui::galactic_press_gate(false, Press::host, settled) == Gate::loading_content, "a fresh host waits for the campaign list");
    expect(ui::galactic_press_gate(false, Press::load_game, unsettled) == Gate::loading_content, "Load Game waits for the campaign list first");
    expect(asked == 0, "the digests are not asked while the campaign list loads");
    // Load Game also waits for the digests, and says so.
    expect(ui::galactic_press_gate(true, Press::load_game, unsettled) == Gate::checking_mod_files, "Load Game waits for an unsettled mod digest");
    expect(ui::galactic_press_gate(true, Press::load_game, settled) == Gate::open, "Load Game opens once the mod digests settled");
    expect(asked == 2, "Load Game asks for the digests");
    expect(ui::galactic_content_gate_text(Gate::open, 0, 0).empty(), "an open gate shows no line");
    expect(ui::galactic_content_gate_text(Gate::loading_content, 0, 0) == "Loading campaign content...", "the list-loading line");
    expect(ui::galactic_content_gate_text(Gate::checking_mod_files, 0, 0) == "Checking mod files...", "no counts known yet");
    expect(ui::galactic_content_gate_text(Gate::checking_mod_files, 1200, 36588) == "Checking mod files (1200 of 36588)...",
        "the mod-file line names how far the check is");
    expect(ui::galactic_content_gate_text(Gate::checking_mod_files, 40000, 36588) == "Checking mod files (36588 of 36588)...",
        "the count never runs past the total");
}

// Owner 2026-11-19: no button stays greyed without a plain reason. The wait line names the first thing the room waits for.
// Owner 2026-11-19: each player's mod check shows next to the name in the room list, and is silent until someone reported it.
void mod_check_tag_shows_each_players_state() {
    expect(ui::mod_check_tag(false, false).empty() && ui::mod_check_tag(false, true).empty(), "an unreported state shows nothing");
    expect(ui::mod_check_tag(true, false) == " - checking mods...", "a player still checking");
    expect(ui::mod_check_tag(true, true) == " - mods ready", "a player done");
    // #8020: the shorter forms of the same note, for a cell too small for the first.
    const auto done = ui::mod_check_tag_tiers(true, true);
    const auto checking = ui::mod_check_tag_tiers(true, false);
    expect(done[0] == ui::mod_check_tag(true, true) && checking[0] == ui::mod_check_tag(true, false), "the first form is the room list's");
    expect(done[1].size() < done[0].size() && done[2].size() < done[1].size(), "each form is shorter than the one before");
    expect(checking[1].size() < checking[0].size() && checking[2].size() < checking[1].size(), "the checking forms shrink too");
    expect(ui::mod_check_tag_tiers(false, true)[0].empty() && ui::mod_check_tag_tiers(false, false)[2].empty(), "an unreported state shows nothing in any form");
}

void wait_line_names_what_the_lobby_waits_for() {
    ui::LobbyWaitInput none;
    expect(ui::lobby_wait_line(none).empty(), "nothing waits: no line");
    ui::LobbyWaitInput room;
    room.checking_mods = {"Fordo #2"};
    expect(ui::lobby_wait_line(room) == "Waiting for Fordo #2 to finish checking mods...", "one player still checking mods");
    room.checking_mods = {"Ann", "Bob"};
    expect(ui::lobby_wait_line(room) == "Waiting for Ann and Bob to finish checking mods...", "two players");
    room.checking_mods = {"Ann", "Bob", "Cy", "Di"};
    expect(ui::lobby_wait_line(room) == "Waiting for Ann, Bob and 2 more to finish checking mods...", "more than two are counted");
    // #9009: a guest who has to answer a prompt is told apart from one whose files are still being compared, and comes first.
    room.answering_mods = {"Fordo #2"};
    expect(ui::lobby_wait_line(room) == "Waiting for Fordo #2 to answer the mod prompt...", "an open mod prompt is named");
    room.answering_mods.clear();
    room.checking_mods = {""};
    expect(ui::lobby_wait_line(room) == "Waiting for a player to finish checking mods...", "a nameless seat is still named");
    room.loading_saved_game = {"Fordo #2"};
    expect(ui::lobby_wait_line(room).find("checking mods") != std::string::npos, "the mod check comes before the saved game load");
    room.checking_mods.clear();
    expect(ui::lobby_wait_line(room) == "Waiting for Fordo #2 to load the saved game...", "a guest still loading the saved game");
    room.start_off = "Waiting for every player to accept the current setup.";
    expect(ui::lobby_wait_line(room) == "Waiting for Fordo #2 to load the saved game...", "the Start reason never hides a waiting player");
    room.loading_saved_game.clear();
    expect(ui::lobby_wait_line(room) == "Waiting for every player to accept the current setup.", "the Start reason shows when nothing else waits");
    room.loading_saved_game = {"Fordo #2"}; room.start_off.clear();
    room.content_loading = "Loading campaign content...";
    expect(ui::lobby_wait_line(room) == "Loading campaign content...", "content loading comes before other players");
    room.restoring = "Restoring saved game... please wait (2:10)";
    expect(ui::lobby_wait_line(room) == "Restoring saved game... please wait (2:10)", "the host's own restore comes before it");
    room.preparing = "Preparing the campaign (0:20)";
    expect(ui::lobby_wait_line(room) == "Preparing the campaign (0:20)", "the preparation comes before the restore");
    room.own_mod_check = "Checking mod files (10 of 20)";
    expect(ui::lobby_wait_line(room) == "Checking mod files (10 of 20)", "a player's own mod check comes first");
}

// #8952: after a refused saved-game restore the room says so (and what to do), never the idle "Waiting for every player ...".
void wait_line_says_a_refused_restore() {
    ui::LobbyWaitInput room;
    room.start_off = "Waiting for every player to accept the current setup.";
    expect(ui::lobby_wait_line(room) == room.start_off, "without a refusal the idle reason shows");
    room.restore_refused = "The saved game was not restored. Pick another saved game.";
    expect(ui::lobby_wait_line(room) == room.restore_refused, "a refused restore replaces the idle Waiting line");
    room.checking_mods = {"Ann"}; room.loading_saved_game = {"Bob"}; room.content_loading = "Loading campaign content...";
    expect(ui::lobby_wait_line(room) == room.restore_refused, "the refusal comes before players still checking or loading and the content line");
    room.restoring = "Restoring saved game... please wait (0:10)";
    expect(ui::lobby_wait_line(room) == room.restoring, "a new restore in progress is said first");
    room.restoring.clear(); room.preparing = "Preparing the campaign (0:20)";
    expect(ui::lobby_wait_line(room) == room.preparing, "the preparation is said before it");
}

// Owner (net-3): the online campaign preparation posted a chat line every second. A status that only counts on reaches
// chat once when it starts (at most once per 30 s while it is not shown in place); a different line still posts at once.
std::size_t chat_lines_with(const ui::ChatLog& log, std::string_view text) {
    return static_cast<std::size_t>(std::count_if(log.lines().begin(), log.lines().end(),
        [&](const ui::ChatLine& line) { return line.text.find(text) != std::string::npos; }));
}

void status_chat_throttle() {
    expect(ui::status_counter_stem("Preparing the campaign (42 s). Gives up after 5 minutes.")
        == "Preparing the campaign (# s). Gives up after 5 minutes.", "the seconds counter becomes one marker, the bound stays");
    expect(ui::status_counter_stem("Checking mod files (1200 of 36588)") == "Checking mod files (# of 36588)", "the done count is a counter");
    expect(ui::status_counter_stem("EAWR-NET-0207: link lost (seat 2, 3 seats)") == "EAWR-NET-0207: link lost (seat 2, 3 seats)",
        "codes, seat numbers and counts that are not counters stay");
    {
        // Owner reports depend on error codes: two errors that differ only in their code both reach chat.
        ui::StatusChatThrottle errors;
        expect(errors.note("EAWR-NET-0207: The room connection failed.", 0, false) == ui::StatusChatPost::first
            && errors.note("EAWR-NET-0208: The room connection failed.", 1000, false) == ui::StatusChatPost::first,
            "a different error code is a different line");
        expect(errors.note("Reconnecting seat 1...", 2000, false) == ui::StatusChatPost::first
            && errors.note("Reconnecting seat 2...", 3000, false) == ui::StatusChatPost::first, "a different seat is a different line");
    }
    const auto line = [](std::uint64_t second) {
        return "Preparing the campaign (" + std::to_string(second) + " s). Gives up after 5 minutes.";
    };
    for (const bool in_place : {false, true}) {
        constexpr std::uint64_t seconds = 300;
        ui::ChatLog log(1000);
        ui::StatusChatThrottle throttle;
        for (std::uint64_t second = 0; second <= seconds; ++second)
            if (throttle.note(line(second), second * 1000, in_place) != ui::StatusChatPost::none) log.add(ui::ChatKind::notice, line(second));
        const auto posted = chat_lines_with(log, "Preparing the campaign");
        expect(posted <= seconds / 30 + 1, "a counting preparation line reaches chat at most once per 30 s, not once per second");
        expect(posted >= 1 && log.lines().front().text == line(0), "the first preparation line reaches chat at once");
        if (in_place) expect(posted == 1, "a line the screen shows in place reaches chat once");
    }
    ui::StatusChatThrottle throttle;
    expect(throttle.note(line(1), 1000, true) == ui::StatusChatPost::first, "a new line posts");
    expect(throttle.note(line(2), 2000, true) == ui::StatusChatPost::none, "its next count does not");
    expect(throttle.note("Waiting for an earlier campaign preparation to finish (3 s).", 3000, true) == ui::StatusChatPost::first,
        "a different line posts at once");
    expect(throttle.note(line(4), 4000, false) == ui::StatusChatPost::first, "switching back is a new line again");
    expect(throttle.note(line(5), 33'999, false) == ui::StatusChatPost::none, "no repeat inside 30 s");
    expect(throttle.note(line(6), 34'000, false) == ui::StatusChatPost::repeat, "a repeat after 30 s when not shown in place");
    expect(throttle.note({}, 35'000, false) == ui::StatusChatPost::none && throttle.note(line(0), 35'500, true) == ui::StatusChatPost::first,
        "an ended line starts fresh: the next preparation posts again");
    // The LAN reconnect countdown counts too.
    ui::StatusChatThrottle grace;
    expect(grace.note("Reconnecting seat 2...\nInitial grace remaining: 9 s", 0, false) == ui::StatusChatPost::first
        && grace.note("Reconnecting seat 2...\nInitial grace remaining: 8 s", 1000, false) == ui::StatusChatPost::none,
        "a countdown in a connection line does not post per second either");
}

// #11138: 8 faction rows and the "+AI" line use all 9 row places of the dialog; every human of a shared slot still gets a
// cell of its own, no two cells overlap and nothing is drawn under the dialog's last row, at any window height. The authored
// geometry is 33 units between rows (not exactly even) with 25 unit boxes on a 768 unit high screen.
void galactic_row_stack() {
    const std::vector<float> units{0.0F, 33.0F, 67.0F, 99.0F, 132.0F, 165.0F, 198.0F, 231.0F, 264.0F};
    for (const float height : {900.0F, 1080.0F, 1440.0F}) { // 1920x1080 and 3440x1440 are wider than 4:3: the height scales
        const float scale = height / 768.0F;
        std::vector<float> top;
        for (const float y : units) top.push_back(160.0F + y * scale);
        const float box = 25.0F * scale;
        const float bottom = top.back() + box;
        // One shared slot of 3 or of 8 humans, and two shared slots.
        const std::vector<std::vector<std::size_t>> rooms{{3, 1, 1, 1, 1, 1, 1, 1, 1}, {8, 1, 1, 1, 1, 1, 1, 1, 1},
            {1, 1, 1, 3, 1, 1, 1, 2, 1}, {4, 4, 0, 0, 0, 0, 0, 0, 0}};
        for (const auto& humans : rooms) {
            const auto stack = ui::galactic_row_stack(top, box, humans);
            expect(stack.cells.size() == 9U && stack.top.size() == 9U, "every row place is laid out");
            float end = 0.0F;
            for (std::size_t row = 0; row < stack.cells.size(); ++row) {
                expect(stack.cells[row] == std::max<std::size_t>(1U, humans[row]), "every human has a cell");
                expect(stack.top[row] >= end - 0.01F, "no row overlaps the one above");
                for (std::size_t cell = 1; cell < stack.cells[row]; ++cell)
                    expect(stack.step >= box * stack.scale, "no cell overlaps the one above");
                end = stack.top[row] + static_cast<float>(stack.cells[row] - 1U) * stack.step + box * stack.scale;
            }
            expect(end <= bottom + 0.01F, "nothing is drawn under the last row");
            expect(stack.scale > 0.6F && stack.scale <= 1.0F, "rows never shrink further than 16 places need");
        }
        expect(ui::galactic_row_stack(top, box, std::vector<std::size_t>{3, 1, 1, 1, 1, 1, 1, 1, 1}).scale == 1.0F,
               "three humans fit without shrinking");
        // Rooms that fit keep the dialog's own places and size.
        const auto plain = ui::galactic_row_stack(top, box, std::vector<std::size_t>{1, 1, 1});
        expect(plain.scale == 1.0F && plain.top == std::vector<float>(top.begin(), top.begin() + 3), "an unshared room is as authored");
        const auto roomy = ui::galactic_row_stack(top, box, std::vector<std::size_t>{3, 1, 1});
        expect(roomy.scale == 1.0F && roomy.top[1] == top[3] && roomy.top[2] == top[4], "rows under a stack move to authored places");
    }
}

// DEV-53: the hidden Colour and Team boxes' space goes half to Name and half to Faction, from the loaded rectangles.
void galactic_row_columns() {
    const auto same = [](const float a, const float b) { return std::abs(a - b) < 0.01F; };
    const ui::RowBox name{100.0F, 200.0F};
    const ui::RowBox faction{310.0F, 150.0F};
    // Colour (40 wide) and Team (ends at 620) both sit right of Faction.
    const auto row = ui::galactic_row_columns(name, faction, 40.0F, 620.0F);
    expect(same(row.name.x, 100.0F), "Name keeps its left edge");
    expect(same(row.faction.x + row.faction.width, 620.0F), "Faction ends where the Team box ends");
    expect(same(row.name.width - name.width, row.faction.width - faction.width), "Name and Faction grow alike");
    expect(same(row.faction.x - (row.name.x + row.name.width), 10.0F), "the gap between Name and Faction stays");
    // A dialog without a Team box, or with one that ends before Faction does, shares the Colour width only.
    for (const std::optional<float> team_end : {std::optional<float>{}, std::optional<float>{250.0F}}) {
        const auto narrow = ui::galactic_row_columns(name, faction, 40.0F, team_end);
        expect(same(narrow.name.width, 220.0F) && same(narrow.faction.x, 330.0F) && same(narrow.faction.width, 170.0F),
               "only the Colour width is shared");
    }
}

// #11367: a long player name gives way to the note behind it (the mods state, or the saved seat and faction), never the reverse.
void long_name_gives_way_to_its_note() {
    // One unit per character, whatever its byte count.
    const auto width = [](const std::string& value) {
        return static_cast<float>(std::count_if(value.begin(), value.end(), [](const char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; }));
    };
    const std::string ellipsis = "\xE2\x80\xA6";
    const std::vector<std::string> seat{" -> seat 1 / Rebellion (left, take it back)", " -> seat 1 / Rebellion"};
    const auto shown = [&](const std::string& name, const float room) { return ui::fit_name_and_note(name, seat, room, width); };
    expect(shown("Solo", 60.0F).text == "Solo" + seat[0] && shown("Solo", 60.0F).whole, "a short name keeps the full note");
    expect(shown("Solo", 30.0F).text == "Solo" + seat[1] && shown("Solo", 30.0F).whole, "the note is shortened before the name is cut");
    const auto cut = shown("Captain Rex of 501st", 32.0F);
    expect(cut.text == "Captain R" + ellipsis + seat[1] && !cut.whole && width(cut.text) == 32.0F,
           "a 20-character name is cut so the seat and faction stay readable");
    // The cut falls between characters, never inside one.
    expect(shown("\xC3\x89\xC3\xA9\xC3\xA8\xC3\xAA\xC3\xAB\xC3\xA0\xC3\xA2", 26.0F).text == "\xC3\x89\xC3\xA9\xC3\xA8" + ellipsis + seat[1],
           "a multi-byte name is cut at a character");
    expect(shown("\xC3\x89\xC3\xA9", 3.0F).text == "\xC3\x89" + ellipsis + seat[1], "at least one character of the name stays");
}

int main() {
    long_name_gives_way_to_its_note();
    expect(eawr::viewer::campaign_in_tab(false, false) && !eawr::viewer::campaign_in_tab(true, false)
        && eawr::viewer::campaign_in_tab(true, true) && !eawr::viewer::campaign_in_tab(false, true),
        "campaign tabs separate multiplayer and single-player rules");
    expect(eawr::viewer::room_campaign_tab("coop", "mp", true, false)
        && !eawr::viewer::room_campaign_tab("mp", "coop", false, true)
        && eawr::viewer::room_campaign_tab("mp", "mp", false, true)
        && !eawr::viewer::room_campaign_tab("mp", "mp", false, true, true)
        && !eawr::viewer::room_campaign_tab("mp", "", false, true),
        "campaign changes and staging re-entry choose the room tab while browsing preserves the chosen tab");
    {
        using eawr::viewer::campaign_tabs;
        const auto both = campaign_tabs(true, true, true);
        expect(both.multiplayer_shown && both.coop_shown && both.coop_selected && !campaign_tabs(true, true, false).coop_selected,
            "with both kinds of campaign both tabs show and the chosen one stays selected");
        const auto no_multiplayer = campaign_tabs(false, true, false);
        expect(!no_multiplayer.multiplayer_shown && no_multiplayer.coop_shown && no_multiplayer.coop_selected,
            "a catalog with no multiplayer campaign leaves out the empty MULTIPLAYER tab and selects the co-op one");
        const auto no_coop = campaign_tabs(true, false, true);
        expect(no_coop.multiplayer_shown && !no_coop.coop_shown && !no_coop.coop_selected, "and the other way round");
        const auto nothing = campaign_tabs(false, false, true);
        expect(nothing.multiplayer_shown && nothing.coop_shown && nothing.coop_selected, "with nothing to list both tabs stay");
    }
    {
        using eawr::viewer::campaign_tab_widths;
        const auto even = campaign_tab_widths(400.0F, 120.0F, 80.0F);
        expect(even.multiplayer == 200.0F && even.coop == 200.0F, "tabs that fit their half share the list width evenly");
        const auto wide = campaign_tab_widths(200.0F, 130.0F, 40.0F);
        expect(wide.multiplayer == 130.0F && wide.coop == 70.0F && wide.multiplayer + wide.coop == 200.0F,
            "a caption wider than its half takes the width it needs from the other tab (not clipped)");
        const auto wide_coop = campaign_tab_widths(200.0F, 40.0F, 130.0F);
        expect(wide_coop.coop == 130.0F && wide_coop.multiplayer == 70.0F, "the same holds for the co-op caption");
        const auto crowded = campaign_tab_widths(100.0F, 150.0F, 50.0F);
        expect(crowded.multiplayer == 75.0F && crowded.coop == 25.0F, "captions too wide for the list share it in proportion");
        const auto none = campaign_tab_widths(0.0F, 10.0F, 10.0F);
        expect(none.multiplayer == 0.0F && none.coop == 0.0F && eawr::viewer::campaign_tab_gap > 0.0F, "no list width, no tabs; a gap sits above the list");
    }
    acceptance_lobby_retries();
    galactic_content_gate_checks();
    wait_line_names_what_the_lobby_waits_for();
    wait_line_says_a_refused_restore();
    mod_check_tag_shows_each_players_state();
    list_and_sort();
    filtering();
    row_text();
    open_seats();
    join_checks();
    chat_and_names();
    host_options();
    human_team_choices();
    staging_rows();
    galactic_row_order();
    galactic_row_stack();
    galactic_row_columns();
    galactic_rows_for_every_faction();
    start_checks();
    start_enabled();
    fixed_source();
    invitation_targets();
    online_source_and_isolation();
    online_rows_and_paging();
    online_password_and_codes();
    online_chat_state();
    lan_menu_chat_acceptance();
    status_chat_throttle();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " LAN lobby contract(s) failed\n";
        return 1;
    }
    std::cout << "LAN lobby contracts passed\n";
    return 0;
}
