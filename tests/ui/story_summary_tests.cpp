// The story summary (WST-58/68): the dialog file's chapter text, the open/refresh/flash model and the goal list.

#include "eawr/presentation/ui/story_summary.hpp"
#include "ui_test_support.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace ui = eawr::presentation::ui;

void expect(const bool condition, const std::string& message) { eawr::test::ui::expect(condition, message.c_str()); }

const std::string dialog =
    "[CHAPTER 0]\r\n\r\nTITLE TEXT_FIRST_TITLE\r\n# MOVIE Skipped_Loop\r\nWAIT 500\r\nSFX Button_Press\r\n"
    "TEXTCOLOR 255 255 255 176\r\nTEXT TEXT_ZERO_A\r\nTEXT TEXT_ZERO_B\r\n# DIALOG SPEECH_ZERO\r\nEXTRA_TEXT\r\n\r\n"
    "[chapter 1]\r\n\r\nTITLE TEXT_SECOND_TITLE\r\nTEXT TEXT_ONE_A\r\nNEWLINE 2\r\nTEXT   TEXT_ONE_B  \r\n";

using Kind = ui::StoryStep::Kind;
using Lines = std::vector<ui::StoryPlayback::Line>;
constexpr ui::StoryColour white{255, 255, 255, 255}, grey{255, 255, 255, 176}, red{255, 24, 39, 255};

std::vector<std::string> keys(const ui::StoryChapterText& chapter) {
    std::vector<std::string> result;
    for (const auto& step : chapter.steps) if (step.kind == Kind::text) result.push_back(step.key);
    return result;
}
struct Script final : ui::StoryPlayback::Source {
    std::vector<std::string> lines;
    std::string text(const std::string_view key) const override { return std::string(key); }
    std::vector<std::string> extra_lines() const override { return lines; }
    void sound(const std::string_view name) const override { sounds.emplace_back(name); }
    void movie(const std::string_view name, const bool loop) const override { media.push_back((loop ? "loop " : "once ") + std::string(name)); }
    void stop_movie() const override { media.emplace_back("stop"); }
    bool speech(const std::string_view name) const override { media.push_back("say " + std::string(name)); return audio; }
    mutable std::vector<std::string> sounds, media;
    [[nodiscard]] std::string last() const { return media.empty() ? std::string{} : media.back(); }
    bool audio{true};
};

void chapters() {
    const auto zero = ui::story_dialog_chapter(dialog, 0);
    expect(zero && zero->steps == std::vector<ui::StoryStep>{{.kind = Kind::title, .key = "TEXT_FIRST_TITLE"}, {.kind = Kind::wait, .count = 500},
        {.kind = Kind::sound, .key = "Button_Press"}, {.kind = Kind::colour, .colour = grey}, {.kind = Kind::text, .key = "TEXT_ZERO_A"}, {.kind = Kind::text, .key = "TEXT_ZERO_B"},
        {.kind = Kind::extra_text}}, "WST-83 chapter 0 gives its keywords in file order, without commented lines");
    const auto one = ui::story_dialog_chapter(dialog, 1);
    expect(one && one->steps == std::vector<ui::StoryStep>{{.kind = Kind::title, .key = "TEXT_SECOND_TITLE"}, {.kind = Kind::text, .key = "TEXT_ONE_A"},
        {.kind = Kind::blank, .count = 2}, {.kind = Kind::text, .key = "TEXT_ONE_B"}},
        "WST-58 the chapter heading is case-insensitive, NEWLINE n gives n blank rows and the last chapter runs to the end");
    expect(!ui::story_dialog_chapter(dialog, 2), "a missing chapter is nothing");
    expect(!ui::story_dialog_chapter({}, 0), "an empty file has no chapter");
    const auto odd = ui::story_dialog_chapter("[CHAPTER 0]\nTEXTCOLOR 1 2\nTEXTCOLOR 1 2 3\nTEXT A\nNEWLINE x\nTEXT B\nNEWLINE 999\nWAIT SPEECH\nWAIT -5\n", 0);
    expect(odd && odd->steps == std::vector<ui::StoryStep>{{.kind = Kind::colour, .colour = {1, 2, 3, 255}}, {.kind = Kind::text, .key = "A"},
        {.kind = Kind::blank, .count = 1}, {.kind = Kind::text, .key = "B"}, {.kind = Kind::blank, .count = 32}, {.kind = Kind::wait}, {.kind = Kind::wait}},
        "a malformed TEXTCOLOR is no colour and three numbers mean opaque; a malformed NEWLINE is one row and a large count is bounded; "
        "WAIT with a word waits nothing");
    expect(odd && odd->first_text_key() == "A" && keys(*odd) == (std::vector<std::string>{"A", "B"}), "the goal's name is the first text line");
}

// #11288: a mission page whose event carries script lines, in the shape mods author it.
void playback() {
    const auto page = ui::story_dialog_chapter("[CHAPTER 10]\nWAIT 500\nSFX Button_Press\nTEXTCOLOR 134 000 175 255\nTEXT NAME\nNEWLINE 1\n"
        "TEXTCOLOR 255 255 255 176\nTEXT BODY\n\nWAIT 1000\nSFX Button_Press\nNEWLINE 2\nEXTRA_TEXT\n", 10);
    const auto titled = ui::story_dialog_chapter("[CHAPTER 1]\nTITLE HEAD\nTEXT T\nEXTRA_TEXT\nNEWLINE 1\nTEXTCOLOR 255 24 39 255\nTEXT U\n", 1);
    expect(page && titled, "the fixture chapters parse");
    if (!page || !titled) return;
    Script script;
    ui::StoryPlayback play;
    expect(play.advance(*titled, 10, script) && play.header() == "HEAD"
        && play.lines() == Lines{{"T", white}, {"", white}, {"U", red}}, "a chapter without WAIT shows at once; text before any TEXTCOLOR is white");
    script.lines = {"Won: 0"};
    play.restart();
    expect(play.lines().empty() && play.header() == "HEAD", "WST-137 another goal empties the list and keeps the header");
    expect(!play.advance(*page, 1'000, script) && !play.advance(*page, 1'499, script) && play.lines().empty(),
        "WST-83 nothing shows before the first WAIT is over");
    const ui::StoryColour purple{134, 0, 175, 255};
    expect(play.advance(*page, 1'500, script) && play.lines() == Lines{{"NAME", purple}, {"", purple}, {"BODY", grey}},
        "the text up to the next WAIT shows together");
    expect(!play.advance(*page, 2'400, script), "the second WAIT runs from when the first text showed");
    script.lines = {"Won: 1", "Lost: 2"};
    expect(play.advance(*page, 2'517, script) && play.lines() == Lines{{"NAME", purple}, {"", purple}, {"BODY", grey}, {"", grey}, {"", grey},
        {"Won: 1", grey}, {"Lost: 2", grey}}, "WST-56 EXTRA_TEXT shows the lines the script gave last, below the authored text");
    expect(play.header() == "HEAD", "a chapter without a TITLE leaves the header alone");
    script.lines = {"Won: 9"};
    expect(!play.advance(*page, 90'000, script) && play.lines().size() == 7, "a page that ended stays as it is");
    play.closed();
    expect(play.header().empty() && play.lines().empty(), "a window opened again starts without a header");
}

// #11396: WST-137, a chapter's SFX keywords start their sound event when the playback reaches them.
void sounds() {
    using Names = std::vector<std::string>;
    const auto page = ui::story_dialog_chapter("[CHAPTER 3]\nWAIT 500\nsfx First_Sound # why\nTEXT A\nSFX\n# SFX Off\nWAIT 1000\nSFX\tSecond_Sound\n", 3);
    expect(page.has_value(), "the sound chapter parses");
    if (!page) return;
    expect(page->first_text_key() == "A", "a sound before the first text does not name the goal");
    Script script;
    ui::StoryPlayback play;
    expect(!play.advance(*page, 100, script) && script.sounds.empty(), "a sound behind a WAIT is not played yet");
    expect(play.advance(*page, 600, script) && script.sounds == Names{"First_Sound"}, "the sound plays with the text it stands beside");
    expect(!play.advance(*page, 900, script) && script.sounds.size() == 1, "a sound plays once");
    expect(!play.advance(*page, 1'600, script) && script.sounds == Names{"First_Sound", "Second_Sound"}, "a step of sound alone redraws nothing");
    play.restart();
    expect(!play.advance(*page, 5'000, script) && script.sounds.size() == 2 && play.advance(*page, 5'500, script) && script.sounds.size() == 3
        && script.sounds.back() == "First_Sound", "showing the page again plays its sounds again");
    play.closed();
    expect(script.sounds.size() == 3, "closing the window starts no sound");
}

// #11431: WST-137, the speaker's hologram and speech of a page.
void movies_and_speech() {
    using Names = std::vector<std::string>;
    const auto page = ui::story_dialog_chapter("[CHAPTER 0]\nTITLE HEAD\nMOVIE First_Loop # who\n# MOVIE Off_Loop\nTEXT A\nWAIT 1000\n"
        "movie_once\tSecond_Clip\nWAIT 1000\nSTOPMOVIE\nMOVIE\n", 0);
    expect(page && page->steps == std::vector<ui::StoryStep>{{.kind = Kind::title, .key = "HEAD"}, {.kind = Kind::movie, .key = "First_Loop"},
        {.kind = Kind::text, .key = "A"}, {.kind = Kind::wait, .count = 1000}, {.kind = Kind::movie_once, .key = "Second_Clip"},
        {.kind = Kind::wait, .count = 1000}, {.kind = Kind::stop_movie}}, "WST-83 the movie keywords are read, a commented one and one without a name are not");
    const auto spoken = ui::story_dialog_chapter("[CHAPTER 1]\nMOVIE Talk_Loop\nDIALOG Line_One\nTEXT B\nWAIT_SPEECH\nTEXT C\nWAIT_SPEECH\nTEXT D\n", 1);
    const auto silent = ui::story_dialog_chapter("[CHAPTER 2]\nTEXT E\nWAIT_SPEECH\nTEXT F\n", 2);
    expect(spoken && silent, "the speech chapters parse");
    if (!page || !spoken || !silent) return;
    Script script;
    ui::StoryPlayback play;
    expect(play.advance(*page, 10, script) && script.media == Names{"loop First_Loop"}, "the hologram starts with the text it stands beside");
    expect(!play.advance(*page, 900, script) && script.media.size() == 1, "a movie is started once");
    expect(!play.advance(*page, 1'010, script) && script.last() == "once Second_Clip", "MOVIE_ONCE plays once; it redraws nothing");
    expect(!play.advance(*page, 2'010, script) && script.media == Names{"loop First_Loop", "once Second_Clip", "stop"}, "STOPMOVIE ends the movie");
    play.restart();
    expect(script.media.size() == 3, "another goal ends no movie by itself");
    expect(play.advance(*spoken, 3'000, script) && script.last() == "say Line_One" && play.speaking() && play.lines().size() == 1,
        "WAIT_SPEECH holds what follows while the speech goes on");
    expect(!play.advance(*spoken, 90'000, script) && play.lines().size() == 1, "however long it takes");
    play.speech_ended();
    expect(play.advance(*spoken, 90'001, script) && play.lines().size() == 3 && !play.speaking(), "its end lets the rest of the page run");
    play.restart();
    expect(play.advance(*spoken, 91'000, script) && play.speaking(), "a page shown again speaks again");
    play.restart();
    expect(play.speaking() && play.advance(*silent, 91'001, script) && play.lines().size() == 1, "a speech outlives its page: the next page waits for it");
    play.closed();
    expect(!play.speaking() && play.advance(*silent, 91'002, script) && play.lines().size() == 2, "a window opened again waits for nothing");
    play.restart();
    script.audio = false;
    expect(play.advance(*spoken, 92'000, script) && play.lines().size() == 3 && !play.speaking(), "without audio no page waits for a speech");
}

// #12455: WST-137, a DIALOG line whose name no speech event has. The window stops every speech, queues nothing and answers as
// for any DIALOG with audio, so no end of a speech arrives by itself.
void unknown_speech() {
    using Names = std::vector<std::string>;
    const auto chapter = [](const std::string& text) { return *ui::story_dialog_chapter("[CHAPTER 1]\n" + text, 1); };
    const auto page = chapter("MOVIE Holo_X\nDIALOG Undefined_Event\nTEXT A\nWAIT_SPEECH\nTEXT B\n");
    {
        Script script;
        ui::StoryPlayback play;
        expect(play.advance(page, 0, script) && play.lines() == Lines{{"A", white}}, "WST-137 an unknown speech is not finished: WAIT_SPEECH holds what follows");
        expect(script.media == Names{"loop Holo_X", "say Undefined_Event"} && play.speaking(), "its name is passed on like any other and the hologram runs on");
        expect(!play.advance(page, 3'600'000, script) && play.lines().size() == 1 && script.media.size() == 2, "however long it takes");
        play.speech_ended();
        expect(play.advance(page, 3'600'001, script) && play.lines() == Lines{{"A", white}, {"B", white}} && !play.speaking(),
            "a later speech that completes lets the rest of the page run");
    }
    {
        Script script;
        ui::StoryPlayback play;
        expect(play.advance(chapter("MOVIE Holo_X\nDIALOG Undefined_Event\nTEXT A\nTEXT B\n"), 0, script) && play.lines().size() == 2
            && script.media == Names{"loop Holo_X", "say Undefined_Event"}, "without a WAIT_SPEECH the text goes on and the hologram still runs");
    }
    {
        Script script;
        ui::StoryPlayback play;
        expect(play.advance(page, 0, script) && play.speaking(), "the page holds");
        play.closed();
        expect(!play.speaking() && play.advance(chapter("TEXT C\nWAIT_SPEECH\nTEXT D\n"), 1, script) && play.lines().size() == 2,
            "closing the window ends the wait");
    }
    {
        Script script;
        script.audio = false;
        ui::StoryPlayback play;
        expect(play.advance(page, 0, script) && play.lines().size() == 2 && !play.speaking() && script.last() == "say Undefined_Event",
            "without audio the page shows all its text and the hologram plays on");
    }
}

void extra_lines() {
    struct Names final : ui::StoryTextNames {
        std::string text(const std::string_view key) const override {
            if (key == "WON") return "Won: %s";
            if (key == "REWARD") return "You receive: %s x %s (100%%)";
            if (key == "METER") return "Meter |>>>_|";
            if (key == "CREDITS") return "credits";
            return std::string(key);
        }
        std::optional<std::string> named_type(const std::string_view name) const override {
            return name == "DROID" ? std::optional<std::string>("Battle Droid") : std::nullopt;
        }
        std::optional<std::string> type(const std::uint64_t id) const override {
            return id == 7 ? std::optional<std::string>("Palace") : std::nullopt;
        }
        std::optional<std::string> object(const std::uint64_t id) const override {
            return id == 9 ? std::optional<std::string>("Kessel") : std::nullopt;
        }
    } const names{};
    const auto lines = [&](std::vector<std::string> tokens) { return ui::story_extra_lines(tokens, names); };
    using Texts = std::vector<std::string>;
    expect(lines({"line:WON", "int:-3", "line:METER", "line:REWARD", "name:DROID", "int:2", "line:WON", "text:CREDITS", "line:WON", "type:7",
        "line:WON", "object:9"}) == Texts{"Won: -3", "Meter |>>>_|", "You receive: Battle Droid x 2 (100%)", "Won: credits", "Won: Palace", "Won: Kessel"},
        "WST-56 each Add_Dialog_Text call is one line with its arguments in order");
    expect(lines({"line:Raw text: 40%% done", "line:WON"}) == Texts{"Raw text: 40% done", "Won: "},
        "a line that is no text id reads as itself; an argument the script left out is empty");
    expect(lines({"line:WON", "object:4"}) == Texts{"Won: "} && lines({"int:4"}).empty() && lines({}).empty(), "an unknown object is empty; no line, no text");
}

void goal_colours() {
    const auto chapter = [](const char* text) { return *ui::story_dialog_chapter(std::string("[CHAPTER 0]\n") + text, 0); };
    const auto purple = chapter("TEXTCOLOR 134 000 175 255\nTEXT A\nTEXTCOLOR 1 1 1 1\nTEXT B\n"), plain = chapter("TEXT C\n");
    ui::StoryGoalInk ink;
    expect(ink.next(plain, false, false) == ui::StoryGoalColours{{128, 128, 255, 255}, {128, 128, 255, 255}}, "WST-138 an unread goal without a colour is light blue");
    expect(ink.next(purple, false, false) == ui::StoryGoalColours{{134, 0, 175, 255}, {134, 0, 175, 255}}, "an unread goal takes its name line's colour");
    expect(ink.next(purple, false, true) == ui::StoryGoalColours{{88, 0, 115, 168}, {172, 172, 255, 255}}, "a read goal fades from the dimmed colour to light blue");
    expect(ink.next(purple, true, true) == ui::StoryGoalColours{{88, 0, 115, 168}, {88, 0, 115, 168}}, "a completed goal is dimmed");
    expect(ink.next(plain, false, false).top == ui::StoryColour{134, 0, 175, 255}, "the colour carries over to a goal that authors none");
}

void summary() {
    using Request = ui::StorySummary::Request;
    ui::StorySummary model;
    model.request(Request::refresh, "Tag", 3);
    expect(!model.visible() && model.revision() == 0, "refresh does nothing while the summary is closed");
    model.request(Request::flash_button, "Tag", 3);
    expect(!model.visible() && model.button_flashing(), "the quiet path flashes the button and opens nothing");
    model.request(Request::open, "Intro_Tag", 9);
    expect(model.visible() && model.button_flashing() && model.tag() == "Intro_Tag" && model.chapter() == 9,
        "WST-144 the popup path opens the summary at the chapter and leaves the button's flash alone");
    model.button_pressed();
    expect(model.visible() && !model.button_flashing(), "WST-144 the button's press ends the flash");
    const auto revision = model.revision();
    model.request(Request::refresh, "Other", 2);
    expect(model.visible() && model.chapter() == 2 && model.revision() > revision, "an open summary refreshes to the new chapter");
    const auto before_quiet = model.revision();
    model.request(Request::refresh_or_flash, "Quiet_Tag", 7);
    expect(model.visible() && !model.button_flashing() && model.tag() == "Quiet_Tag" && model.chapter() == 7
        && model.revision() > before_quiet, "WST-70 a quiet request refreshes the real open summary");
    model.close();
    expect(!model.visible(), "closing hides the summary");
    model.request(Request::refresh_or_flash, "Closed_Tag", 8);
    expect(!model.visible() && model.button_flashing() && model.tag() == "Quiet_Tag",
        "WST-70 the same quiet request flashes only while the summary is closed");
    model.button_pressed();
    expect(!model.button_flashing(), "WST-144 the press ends a quiet mission's flash");
    model.request(Request::flash_button, "Tag", 3);
    model.stop_button_flash();
    expect(!model.button_flashing() && !model.visible(), "WST-144 a script stops the flash without opening the summary");
}
void quiet_notice() {
    using Notice = ui::StoryQuietNotice;
    struct Line {
        std::string text;
        bool urgent{};
        std::string sound{};
    };
    for (const bool sound_on : {true, false}) {
        std::deque<Line> queue{{"waiting"}};
        double delay = 2.0;
        const auto notice = ui::story_quiet_notice("Holocron updated", "Mission_Added", sound_on);
        expect(notice.sound == (sound_on ? "Mission_Added" : ""),
            "WST-144 the mission sound plays immediately when enabled");
        notice.enqueue(queue, delay, Line{"Holocron updated"});
        expect(queue.size() == 2 && queue.front().text == "Holocron updated" && queue.back().text == "waiting",
            "WST-144 the transmission precedes waiting lines");
        expect(queue.front().urgent && queue.front().sound.empty() && delay == 0.0,
            "WST-144 the transmission interrupts the delay and uses the faction's urgent cue");
    }
    std::deque<Line> queue{{"waiting"}};
    double delay = 2.0;
    const auto sound_only = ui::story_quiet_notice("", "Mission_Added", true);
    sound_only.enqueue(queue, delay, Line{""});
    expect(sound_only.sound == "Mission_Added" && queue.size() == 1 && queue.front().text == "waiting" && delay == 2.0,
        "WST-144 without transmission text the mission sound plays without disturbing the queue");
    expect(ui::story_quiet_notice("", "Mission_Added", false) == Notice{}, "WST-70 no text and the sound off: nothing to say");
    expect(ui::story_quiet_notice("", "", true) == Notice{}, "WST-70 a faction without a mission sound plays none");
}
ui::StoryGoalRow goal(const char* tag, std::int64_t chapter, bool completed = false, bool remove_after_viewed = false) {
    ui::StoryGoalRow row;
    row.tag = tag; row.dialog = "dialog_x"; row.chapter = chapter; row.completed = completed;
    row.remove_after_viewed = remove_after_viewed;
    return row;
}
std::vector<std::string> tags(const ui::StorySummary& model) {
    std::vector<std::string> result;
    for (const auto* row : model.rows()) result.push_back(row->tag);
    return result;
}

void goals() {
    using Request = ui::StorySummary::Request;
    using Tab = ui::StorySummary::Tab;
    ui::StorySummary model;
    expect(!model.has_goals(), "WGUI-36 no goal: the button has nothing to open");
    model.set_goal(goal("Older", 1));
    model.set_goal(goal("Newer", 2));
    expect(model.has_goals() && tags(model) == (std::vector<std::string>{"Newer", "Older"}),
        "WST-68 a new goal goes to the head of the list");
    model.set_goal(goal("Older", 5));
    expect(tags(model) == (std::vector<std::string>{"Newer", "Older"}) && model.goals().back().chapter == 5,
        "a known tag is updated in place");
    expect(!model.visible() && !model.viewed("Newer"), "a goal nobody has read is unviewed");

    model.request(Request::open, "Newer", 2);
    expect(model.visible() && model.selected() && model.selected()->tag == "Newer" && model.chapter() == 2 && model.viewed("Newer")
        && !model.viewed("Older"), "WST-68 opening at a goal shows its chapter and marks that goal viewed");
    model.select("Older");
    expect(model.tag() == "Older" && model.chapter() == 5 && model.viewed("Older"),
        "selecting a row shows that goal's chapter (its own chapter) and marks it viewed");
    model.select("Missing");
    expect(model.tag() == "Older", "selecting a tag that is not listed changes nothing");

    model.set_goal(goal("Older", 5, true));
    expect(model.tag() == "Newer" && tags(model) == (std::vector<std::string>{"Newer"}),
        "a goal that completes leaves the Active tab and the selection moves to the tab's first goal");
    expect(!model.listed_viewed("Newer"), "WST-138 reading a goal does not recolour the list that is up");
    const auto showing = model.showing();
    model.choose_tab(Tab::completed);
    expect(model.showing() != showing && model.listed_viewed("Newer"), "a tab fills the list again and plays its first goal from the start");
    expect(model.tab() == Tab::completed && tags(model) == (std::vector<std::string>{"Older"}) && model.tag() == "Older"
        && model.chapter() == 5, "the Completed tab lists completed goals and selects its first");
    model.choose_tab(Tab::active);
    expect(model.tag() == "Newer", "choosing a tab selects its first goal");

    ui::StorySummary hidden;
    hidden.set_goal(goal("Shown", 0));
    auto secret = goal("Secret", 0); secret.hidden = true;
    hidden.set_goal(secret);
    expect(tags(hidden) == (std::vector<std::string>{"Shown"}), "a hidden goal is on neither tab");
    hidden.erase_goal("Shown");
    expect(!hidden.has_goals(), "only hidden goals left: the button has nothing to open");

    ui::StorySummary removal;
    removal.set_goal(goal("Keep", 0));
    removal.set_goal(goal("Once", 1, false, true));
    removal.set_goal(goal("Unread", 2, false, true));
    removal.request(Request::open, "Once", 1);
    removal.select("Keep");
    expect(removal.close() == 1 && !removal.visible(), "WST-68 closing drops a goal that is viewed and remove-after-viewed");
    expect(tags(removal) == (std::vector<std::string>{"Unread", "Keep"}) && !removal.viewed("Once"),
        "a tagged (kept) goal and a goal never read both stay");
    removal.request(Request::open, "Unread", 2);
    expect(removal.visible() && removal.viewed("Unread") && removal.tag() == "Unread", "reading it marks it viewed");
    expect(removal.close() == 1 && tags(removal) == (std::vector<std::string>{"Keep"}) && removal.tag() == "Keep",
        "and closing drops it too; the selection settles on what is left");

    ui::StorySummary reopened;
    reopened.set_goal(goal("Done", 3, true));
    reopened.request(Request::open, "Done", 3);
    expect(reopened.tab() == Tab::completed && reopened.selected() && reopened.selected()->tag == "Done",
        "an open at a completed goal shows the Completed tab");
    reopened.clear_goals();
    expect(!reopened.has_goals() && reopened.tag().empty(), "clearing the goals leaves nothing selected");
}
} // namespace

void story_summary_contracts() {
    chapters(); playback(); sounds(); movies_and_speech(); unknown_speech(); extra_lines(); goal_colours();
    summary();
    quiet_notice();
    goals();
}
