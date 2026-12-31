// The in-game match chat window (#9181): the Revised data file (shipped defaults, rejections, layer rule), the line
// formatting, wrapping, the wall-time window (order, expiry, eviction) and the input state. Synthetic XML in temporary
// folders plus the shipped file; no game data, no engine.

#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/match_chat_window.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui_test_support.hpp"
#include "../support/runtime_path.hpp"

#include <algorithm>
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
namespace chat = presentation::ui::match_chat;
using test::ui::expect;

fs::path scratch_root() {
    static const auto root = fs::temp_directory_path()
        / ("eawr-match-chat-window-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    return root;
}
fs::path write_layer(const std::string& layer, const std::string& file, const std::string& text) {
    const auto root = scratch_root() / layer;
    const auto path = root / "XML" / fs::path(file);
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
    return root;
}
template <typename Use>
void with_layers(const std::vector<fs::path>& roots, Use&& use) {
    std::vector<vfs::MountSpec> mounts;
    for (std::size_t index = 0; index < roots.size(); ++index) mounts.push_back({"layer" + std::to_string(index), roots[index], "data", {}});
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the synthetic layers mount");
    if (files) use(files.value());
}

// The shipped file's text with one element replaced (or removed when `with` is empty), for the rejection cases.
std::string shipped_text() {
    const auto directory = testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tools/revised_mp_chat", EAWR_SOURCE_DIR "/tools/revised_mp_chat");
    std::ifstream in(directory / "RevisedMpChat.xml", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
std::string changed(const std::string& tag, const std::string& with) {
    auto text = shipped_text();
    const auto open = text.find("<" + tag + ">");
    const auto close = text.find("</" + tag + ">");
    if (open == std::string::npos || close == std::string::npos) return text;
    return text.substr(0, open) + (with.empty() ? std::string() : "<" + tag + ">" + with + "</" + tag + ">") + text.substr(close + tag.size() + 3);
}
chat::Parsed<chat::WindowStyle> parse(const std::string& text) {
    chat::Parsed<chat::WindowStyle> result;
    const auto layer = write_layer("p" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()), "RevisedMpChat.xml", text);
    with_layers({layer}, [&](const vfs::Vfs& files) {
        const auto document = data::load_document(files, "Data/XML/RevisedMpChat.xml");
        expect(bool(document), "the synthetic file is well formed XML");
        if (document) result = chat::parse_window_style(document.value());
    });
    return result;
}

void test_the_shipped_file() {
    const auto parsed = parse(shipped_text());
    expect(parsed.value.has_value(), "the shipped file is valid");
    if (!parsed.value) return;
    const auto& style = *parsed.value;
    // The retail code numbers, each with its source tag in the file (WGUI-82/83/151/152).
    expect(style.x == 0.01 && style.y == 0.075, "WGUI-82: the chat window sits at 0.01, 0.075");
    expect(style.font_name == "Arial" && style.font_bold && style.font_size == 9.0, "WGUI-82: Arial Bold 9");
    expect(!style.fade && style.oldest_at_top, "WGUI-82: no fade, the oldest line at the top");
    expect(style.wrap_width == 0.8, "WGUI-151: wrap at 0.8 of the width");
    expect(style.expiry_ms == 10000 && style.max_lines == 24, "WGUI-83/152: ten seconds, 24 lines");
    expect(style.dialog_name == "IDD_INGAME_CHAT_DIALOG" && style.edit_control == "IDC_IME_EDITBOX"
            && style.team_control == "IDC_TEAM_MEMBERS_ONLY", "the authored chat dialog and its two controls");
    expect(style.all_key == "TEXT_CHAT_MESSAGE_ALL" && style.team_key == "TEXT_CHAT_MESSAGE_TEAM"
            && style.left_key == "TEXT_PLAYER_LEFT_GAME", "the retail text keys");
}

void test_rejections() {
    expect(!parse(changed("Position", "0.01")).value, "a one number position is refused");
    expect(!parse(changed("Position", "1.5 0.1")).value, "a position off the screen is refused");
    expect(!parse(changed("Font_Size", "0")).value, "a zero font size is refused");
    expect(!parse(changed("Wrap_Width", "0")).value, "a zero wrap width is refused");
    expect(!parse(changed("Expiry_Ms", "5")).value, "an expiry under a second is refused");
    expect(!parse(changed("Max_Lines", "1")).value, "fewer than three lines is refused");
    expect(!parse(changed("Fade", "maybe")).value, "a fade that is not Yes or No is refused");
    expect(!parse(changed("Expiry_Ms", "")).value, "a missing value is refused: the file carries every number");
    expect(!parse(changed("Edit_Control", "bad name")).value, "a control name with a space is refused");
    expect(!parse(changed("Spectator", "")).value, "a missing text key is refused");
    expect(!parse("<Other/>").value, "another root is refused");
}

void test_layers() {
    const auto lower = write_layer("lower", "RevisedMpChat.xml", shipped_text());
    const auto replacing = write_layer("replacing", "RevisedMpChat.xml", changed("Expiry_Ms", "20000"));
    const auto broken = write_layer("broken", "RevisedMpChat.xml", changed("Max_Lines", "1"));
    const auto none = write_layer("none", "Other.xml", "<Other/>");
    with_layers({none}, [](const vfs::Vfs& files) {
        const auto result = chat::load_window_style(files);
        expect(!result.value && !result.invalid, "no file in any layer: no chat window, nothing to report");
    });
    with_layers({replacing, lower}, [](const vfs::Vfs& files) {
        const auto result = chat::load_window_style(files);
        expect(result.value && result.value->expiry_ms == 20000 && !result.invalid, "a valid higher layer replaces the lower one");
    });
    with_layers({broken, lower}, [](const vfs::Vfs& files) {
        const auto result = chat::load_window_style(files);
        expect(result.value && result.value->expiry_ms == 10000 && result.invalid && !result.first_error.empty(),
            "an invalid higher layer keeps the valid lower one and is reported");
    });
    with_layers({broken}, [](const vfs::Vfs& files) {
        const auto result = chat::load_window_style(files);
        expect(!result.value && result.invalid, "an invalid only file means no chat window");
    });
}

chat::WindowStyle shipped_style() {
    auto parsed = parse(shipped_text());
    expect(parsed.value.has_value(), "the shipped style parses for the window tests");
    return parsed.value.value_or(chat::WindowStyle{});
}
const auto words_function = [](std::string_view key) -> std::string {
    if (key == "TEXT_CHAT_MESSAGE_ALL") return "(All)";
    if (key == "TEXT_CHAT_MESSAGE_TEAM") return "(Team)";
    if (key == "TEXT_PLAYER_LEFT_GAME") return "has left the game";
    if (key == "TEXT_EAWR_CHAT_SPECTATOR") return "[Spec]";
    if (key == "TEXT_EAWR_CHEAT_USED") return "used";
    return std::string(key);
};
// One unit per byte.
const chat::TextOf words(words_function);
const auto width_function = [](std::string_view text) { return static_cast<double>(text.size()); };
const chat::Measure width(width_function);

chat::SnapshotIn snapshot_of(std::vector<chat::LineIn> lines) {
    chat::SnapshotIn snapshot;
    snapshot.seats = {{"Anna", 0}, {"Bo", 1}, {"Cy", 2}};
    snapshot.lines = std::move(lines);
    return snapshot;
}

void test_formatting() {
    const auto style = shipped_style();
    const auto snapshot = snapshot_of({});
    expect(chat::format_line({1, 1, false, false, false, "hi"}, snapshot, style, words) == "Bo (All): hi", "WGUI-151: name, label, colon, text");
    expect(chat::format_line({2, 0, true, false, false, "go"}, snapshot, style, words) == "Anna (Team): go", "a team line says (Team)");
    expect(chat::format_line({3, 2, false, true, false, "watching"}, snapshot, style, words) == "[Spec] Cy (All): watching", "a spectator's line carries the tag");
    expect(chat::format_line({0, 1, false, false, true, ""}, snapshot, style, words) == "Bo has left the game", "the system line");
    expect(chat::format_line({0, 1, false, false, true, "money", true, 1}, snapshot, style, words) == "Bo used money", "DC-7: the cheat announcement line");
    expect(chat::format_line({4, 7, false, false, false, "x"}, snapshot, style, words) == "Player 8 (All): x", "an unnamed seat reads Player N");
    expect(chat::notice_key(chat::SendResult::rate_limited, style) == "TEXT_EAWR_CHAT_RATE_LIMITED"
            && chat::notice_key(chat::SendResult::sent, style).empty() && chat::notice_key(chat::SendResult::empty, style).empty(),
        "a rate cap has a notice, a sent or empty line has none");
}

void test_wrapping() {
    const auto lines = chat::wrap("one two three four", 9, width);
    expect(lines == std::vector<std::string>({"one two", "three", "four"}), "words wrap at spaces to the width");
    const auto cut = chat::wrap("abcdefghij", 4, width);
    expect(cut == std::vector<std::string>({"abcd", "efgh", "ij"}), "a word wider than the window is cut");
    const auto utf8 = chat::wrap("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 4, width); // four two-byte characters, 8 units
    expect(utf8.size() == 2 && utf8[0] == "\xC3\xA9\xC3\xA9" && utf8[1] == "\xC3\xA9\xC3\xA9", "a cut never splits a UTF-8 character");
    expect(chat::wrap("short", 40, width) == std::vector<std::string>({"short"}), "a short line stays one");
}

void test_the_window() {
    auto style = shipped_style();
    chat::Window window(style);
    window.update(snapshot_of({{1, 0, false, false, false, "first"}}), 1000, 80, width, words);
    window.update(snapshot_of({{1, 0, false, false, false, "first"}, {2, 1, true, false, false, "second"}}), 1500, 80, width, words);
    expect(window.rows().size() == 2 && window.rows()[0].text == "Anna (All): first" && window.rows()[1].text == "Bo (Team): second",
        "WGUI-82: the oldest line is at the top");
    expect(window.rows()[0].expires_ms == 11000 && window.rows()[1].expires_ms == 11500, "WGUI-83: a line stays ten seconds of wall time");
    window.update(snapshot_of({{1, 0, false, false, false, "first"}, {2, 1, true, false, false, "second"}}), 2000, 80, width, words);
    expect(window.rows().size() == 2, "a line already shown is not shown twice");
    window.update(snapshot_of({{1, 0, false, false, false, "first"}, {2, 1, true, false, false, "second"}, {3, 2, false, false, false, "third"}}),
        10999, 80, width, words);
    expect(window.rows().size() == 3, "a third line arrives before the first expires");
    window.expire(11000);
    expect(window.rows().size() == 2 && window.rows().front().text == "Bo (Team): second", "WGUI-85: expiry removes from the oldest end, at the deadline");
    window.expire(11499);
    expect(window.rows().size() == 2, "the second stays until its own deadline");
    window.expire(11500);
    expect(window.rows().size() == 1 && window.rows().front().text == "Cy (All): third", "the second expires with its own deadline");
    // #10816: after clear() nothing is left, and a next session's first lines (same sequences, same seats) show.
    chat::Window next(style);
    const auto old_match = snapshot_of({{1, 0, false, false, false, "old"}, {0, 2, false, false, true, ""},
        {0, 1, false, false, true, "money", true, 1}});
    next.update(old_match, 0, 80, width, words);
    next.clear();
    expect(next.rows().empty() && next.take_dirty(), "#10816: clearing empties the window and asks for a redraw");
    next.update(old_match, 100, 80, width, words);
    expect(next.rows().size() == 3, "#10816: the next session's line, departure and cheat are not taken for ones already shown");
    // WGUI-83: 24 lines keep 23.
    chat::Window busy(style);
    std::vector<chat::LineIn> many;
    for (std::uint64_t i = 1; i <= 40; ++i) many.push_back({i, 0, false, false, false, "m" + std::to_string(i)});
    busy.update(snapshot_of(many), 5000, 80, width, words);
    expect(busy.rows().size() == style.max_lines - 1 && busy.rows().back().text == "Anna (All): m40" && busy.rows().front().text == "Anna (All): m18",
        "WGUI-83: the oldest go before an append, so 23 of 24 stay");
    // A wrapped message is one row per wrapped line, each expiring on its own (WGUI-151).
    chat::Window narrow(style);
    narrow.update(snapshot_of({{1, 0, false, false, false, "aaaa bbbb cccc"}}), 0, 12, width, words);
    expect(narrow.rows().size() >= 2, "a long message wraps to several rows");
    // A system line shows once per seat.
    chat::Window left(style);
    left.update(snapshot_of({{0, 2, false, false, true, ""}}), 0, 80, width, words);
    left.update(snapshot_of({{0, 2, false, false, true, ""}}), 100, 80, width, words);
    expect(left.rows().size() == 1 && left.rows()[0].text == "Cy has left the game", "the left-the-game line shows once");
    // Hot join: another person took the seat. Old lines keep the old name and colour, and the new person's departure shows as well.
    chat::Window taken(style);
    const chat::SeatIn former{"Dee", 5};
    taken.update(snapshot_of({{1, 2, false, false, false, "old", false, 0, former}, {0, 2, false, false, true, "", false, 1, former},
        {0, 2, false, false, true, "money", true, 1, former}, {2, 2, false, false, false, "new"}, {0, 2, false, false, true, "", false, 2}}), 0, 80, width, words);
    expect(taken.rows().size() == 5 && taken.rows()[0].text == "Dee (All): old" && taken.rows()[1].text == "Dee has left the game"
        && taken.rows()[2].text == "Dee used money" && taken.rows()[3].text == "Cy (All): new" && taken.rows()[4].text == "Cy has left the game",
        "each line names the person it is from");
    expect(taken.rows()[0].colour_index == 5 && taken.rows()[3].colour_index == 2, "and has their colour");
    // DC-7 #8374: a cheat announcement shows once per identity, and two cheats of one seat both show.
    chat::Window cheats(style);
    cheats.update(snapshot_of({{0, 1, false, false, true, "money", true, 1}}), 0, 80, width, words);
    cheats.update(snapshot_of({{0, 1, false, false, true, "money", true, 1}, {0, 1, false, false, true, "spawn", true, 2}}), 100, 80, width, words);
    expect(cheats.rows().size() == 2 && cheats.rows()[0].text == "Bo used money" && cheats.rows()[1].text == "Bo used spawn",
        "DC-7: each cheat announcement shows once");
    // The sender's lobby colour index travels with the row; a notice is its own kind.
    expect(window.rows().front().colour_index == 2 && !window.rows().front().notice, "rows carry the sender's colour index");
    expect(window.rows().front().sender == 2, "wrapped rows retain the sender seat");
    std::vector<chat::SeatColour> colours(3);
    colours[2] = std::array<std::uint8_t, 3>{1, 2, 3};
    expect(chat::row_seat_colour(window.rows().front(), colours) == colours[2], "the whole line uses its sender's seat colour");
    colours[2] = std::array<std::uint8_t, 3>{4, 5, 6};
    expect(chat::row_seat_colour(window.rows().front(), colours) == colours[2], "an existing line follows a changed seat colour");
    window.notice("Slow down.", 12000, 80, width);
    expect(window.rows().back().notice, "a notice row is flagged");
    expect(!chat::row_seat_colour(window.rows().back(), colours), "local notices keep their authored colour");
    expect(window.take_dirty() && !window.take_dirty(), "a redraw flag is taken once");
}

void test_the_input() {
    chat::Input input;
    chat::Input::Submission out;
    expect(input.submit(out) == chat::Input::Result::none && !input.is_open(), "a closed box submits nothing");
    input.toggle_team_only();
    expect(!input.team_only(), "Tab does nothing while the box is closed");
    input.open(false);
    expect(input.is_open() && input.text().empty() && !input.team_only(), "WGUI-148: opening clears the text");
    input.toggle_team_only();
    expect(input.team_only(), "Tab ticks the team-only box");
    input.set_text("   ");
    expect(input.submit(out) == chat::Input::Result::none && input.is_open(), "WGUI-149: empty text does nothing and the box stays");
    input.set_text("form up");
    expect(input.submit(out) == chat::Input::Result::submitted && out.text == "form up" && out.team_only, "a line goes out on the chosen channel");
    expect(input.is_open() && input.text().empty() && input.team_only(), "WGUI-149: the box stays open, empty, the choice stored");
    expect(input.cancel() == chat::Input::Result::closed && !input.is_open(), "Escape closes");
    input.open(false);
    expect(input.team_only(), "WGUI-148: the retained team-only choice returns on the next open");
    (void)input.cancel();
    input.open(true);
    input.toggle_team_only();
    input.set_text("hello");
    expect(input.spectator() && !input.team_only(), "a spectator never has team-only");
    expect(input.submit(out) == chat::Input::Result::submitted && !out.team_only, "a spectator's line goes to everyone");
}

} // namespace

int main() {
    test_the_shipped_file();
    test_rejections();
    test_layers();
    test_formatting();
    test_wrapping();
    test_the_window();
    test_the_input();
    eawr::testing::remove_temp_directory(scratch_root());
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " match chat window check(s) failed\n";
        return 1;
    }
    std::cout << "match chat window: all checks passed\n";
    return 0;
}
