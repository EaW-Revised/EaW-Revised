// Submod patches (docs/submod-patches.md) through a real mount: small files in, merged bytes out.

#include "../support/check.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/core/prepared_content.hpp"
#include "eawr/vfs/patches.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace vfs = eawr::vfs;

eawr::testing::Checker checker;
void expect(const bool condition, const std::string& message) { checker.check(condition, message, std::cerr); }

using Files = std::vector<std::pair<std::string, std::string>>; // path below Data, text

// Layers strongest first, as a mount takes them; removed with the object.
class Mods {
public:
    explicit Mods(const std::vector<std::pair<std::string, Files>>& layers) {
        static int number = 0;
        root_ = fs::temp_directory_path() / ("eawr-patches-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
            + "-" + std::to_string(++number));
        for (const auto& [name, files] : layers) {
            const auto folder = root_ / std::to_string(specs_.size()); // a layer id may hold a ':'
            fs::create_directories(folder);
            for (const auto& [path, text] : files) {
                fs::create_directories((folder / path).parent_path());
                std::ofstream(folder / path, std::ios::binary) << text;
            }
            specs_.push_back({.layer_id = name, .data_root = folder, .loose_logical_prefix = "data", .active_archives = {}});
        }
        auto mounted = vfs::Vfs::mount(specs_);
        expect(static_cast<bool>(mounted), "the fixture mounts");
        if (mounted) files = std::make_shared<const vfs::Vfs>(std::move(mounted).value());
        else files = std::make_shared<const vfs::Vfs>();
    }
    ~Mods() { eawr::testing::remove_temp_directory(root_); }
    Mods(const Mods&) = delete;
    Mods& operator=(const Mods&) = delete;

    [[nodiscard]] std::string text(const std::string& path) const {
        const auto bytes = files->open("data/" + path);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : "(missing)";
    }
    [[nodiscard]] vfs::PatchFeature feature(const std::size_t at = 0) const {
        const auto features = files->patch_features();
        return at < features.size() ? features[at] : vfs::PatchFeature{};
    }
    std::shared_ptr<const vfs::Vfs> files;

private:
    fs::path root_;
    std::vector<vfs::MountSpec> specs_;
};

std::string patch(const std::string& path, const std::string& changes) {
    return "<patch>\n  <file path=\"" + path + "\">" + changes + "</file>\n</patch>\n";
}

// One submod with one patch over one mod file.
struct Case {
    std::string path, before, changes;
    Files extra{};
};
void gives(const std::string& name, const Case& test, const std::string& after) {
    Files submod = test.extra;
    submod.emplace_back("EAWR/Patches/one.eawpatch", patch(test.path, test.changes));
    const Mods mods({{"submod", submod}, {"mod", {{test.path, test.before}}}});
    const auto feature = mods.feature();
    expect(feature.state == vfs::PatchState::applied, name + ": applies, not \"" + feature.problem + "\"");
    const auto text = mods.text(test.path);
    expect(text == after, name + ": gives\n" + text + "\ninstead of\n" + after);
}
void refuses(const std::string& name, const Case& test, const std::string_view problem) {
    Files submod = test.extra;
    submod.emplace_back("EAWR/Patches/one.eawpatch", patch(test.path, test.changes));
    const Mods mods({{"submod", submod}, {"mod", {{test.path, test.before}}}});
    const auto feature = mods.feature();
    expect(feature.state == vfs::PatchState::failed && feature.problem.find(problem) != std::string::npos,
        name + ": fails with \"" + std::string(problem) + "\", not \"" + feature.problem + "\"");
    expect(mods.text(test.path) == test.before, name + ": leaves the mod's file alone");
}

const std::string constants = "<?xml version=\"1.0\"?>\r\n<GameConstants>\r\n\t<Range> 2000 </Range> <!-- far -->\r\n\t<Empty/>\r\n</GameConstants>\r\n";

void values() {
    const std::string path = "Xml/GameConstants.xml";
    gives("set", {path, constants, R"(<set sel="/GameConstants/Range" old="2000" value="750"/>)"},
        "<?xml version=\"1.0\"?>\r\n<GameConstants>\r\n\t<Range>750</Range> <!-- far -->\r\n\t<Empty/>\r\n</GameConstants>\r\n");
    gives("set in an empty tag", {path, constants, R"(<set sel="/gameconstants/EMPTY" value="a &lt; b"/>)"},
        "<?xml version=\"1.0\"?>\r\n<GameConstants>\r\n\t<Range> 2000 </Range> <!-- far -->\r\n\t<Empty>a &lt; b</Empty>\r\n</GameConstants>\r\n");
    gives("set creates", {path, constants, R"(<set sel="/GameConstants/Queue" value="15" create="yes"/>)"},
        "<?xml version=\"1.0\"?>\r\n<GameConstants>\r\n\t<Range> 2000 </Range> <!-- far -->\r\n\t<Empty/>\r\n\t<Queue>15</Queue>\r\n</GameConstants>\r\n");
    gives("the wanted value is already there", {path, constants, R"(<set sel="/GameConstants/Range" old="1" value="2000"/>)"}, constants);
    gives("set an attribute", {"Xml/A.xml", "<A><B Name='x' Kind=\"old\"/></A>", R"(<set sel="/A/B[@Name='X']/@kind" value="new"/>)"},
        "<A><B Name='x' Kind=\"new\"/></A>");
    refuses("another value", {path, constants, R"(<set sel="/GameConstants/Range" old="1500" value="750"/>)"},
        "Xml/GameConstants.xml, change 1 (set): '/GameConstants/Range': expected the value '1500', found '2000'");
    refuses("a typing error in the address", {path, constants, R"(<set sel="/GameConstants/Rnge" value="750"/>)"}, "expected 1, found 0");
    refuses("a typing error in a setting", {path, constants, R"(<set sel="/GameConstants/Range" vaule="750"/>)"}, "unknown setting \"vaule\"");
    refuses("an unknown action", {path, constants, R"(<swap sel="/GameConstants/Range"/>)"}, "unknown action <swap>");
    refuses("an address that is none", {path, constants, R"(<set sel="//Range" value="1"/>)"}, "cannot read the address");
    refuses("a value with children", {path, constants, R"(<set sel="/GameConstants" value="1"/>)"}, "holds other elements");
    refuses("half a feature", {path, constants, R"(<set sel="/GameConstants/Range" value="1"/><remove sel="/GameConstants/Gone"/>)"},
        "change 2 (remove)");
}

const std::string story = "<Story>\n    <Event Name=\"One\">\n        <Button>a</Button>\n    </Event>\n\n    <Event Name=\"Two\">\n"
                          "        <Button>b</Button>\n    </Event>\n    <Row> x, y </Row>\n    <Row>x, y</Row>\n</Story>\n";

void elements() {
    const std::string path = "Xml/Story.xml";
    gives("remove takes its own lines", {path, story, R"(<remove sel="/Story/Event[@Name='one'][Button='a']"/>)"},
        "<Story>\n\n    <Event Name=\"Two\">\n        <Button>b</Button>\n    </Event>\n    <Row> x, y </Row>\n    <Row>x, y</Row>\n</Story>\n");
    gives("a row by its value, twice", {path, story, R"(<set sel="/Story/Row[.='x, y']" matches="2" value="z"/>)"},
        "<Story>\n    <Event Name=\"One\">\n        <Button>a</Button>\n    </Event>\n\n    <Event Name=\"Two\">\n        <Button>b</Button>\n"
        "    </Event>\n    <Row>z</Row>\n    <Row>z</Row>\n</Story>\n");
    gives("a row that already has the new value", {path, "<S><Row>z</Row></S>", R"(<set sel="/S/Row[.='x']" value="z"/>)"}, "<S><Row>z</Row></S>");
    gives("add in every parent", {path, story, "<add sel=\"/Story/Event\" matches=\"all\"><Extra>1</Extra></add>"},
        "<Story>\n    <Event Name=\"One\">\n        <Button>a</Button>\n    \t<Extra>1</Extra>\n    </Event>\n\n    <Event Name=\"Two\">\n"
        "        <Button>b</Button>\n    \t<Extra>1</Extra>\n    </Event>\n    <Row> x, y </Row>\n    <Row>x, y</Row>\n</Story>\n");
    gives("add after", {path, "<L>\n  <F>a</F>\n  <F>b</F>\n</L>", R"(<add sel="/L/F[.='a']" pos="after"><F>new</F></add>)"},
        "<L>\n  <F>a</F>\n  <F>new</F>\n  <F>b</F>\n</L>");
    gives("add before and prepend", {path, "<L>\n  <F>a</F>\n</L>", R"(<add sel="/L/F" pos="before"><F>0</F></add><add sel="/L" pos="prepend"><G/></add>)"},
        "<L>\n\t<G/>\n  <F>0</F>\n  <F>a</F>\n</L>");
    gives("add to a closed tag", {path, "<L/>", "<add sel=\"/L\"><F>1</F></add>"}, "<L>\n\t<F>1</F>\n</L>");
    gives("replace", {path, "<L>\n  <F>a</F>\n</L>", "<replace sel=\"/L/F\"><G>1</G><G>2</G></replace>"}, "<L>\n  <G>1</G>\n  <G>2</G>\n</L>");
    gives("a digit-leading root", {path, "<181st><A>1</A></181st>", R"(<set sel="/181st/A" value="2"/>)"}, "<181st><A>2</A></181st>");
    refuses("two matches", {path, story, "<remove sel=\"/Story/Event\"/>"}, "expected 1, found 2");
    refuses("the same row again", {path, story, "<add sel=\"/Story\"><Row>x, y</Row></add>"}, "is already there");
    refuses("the same name again", {path, story, "<add sel=\"/Story\"><Event Name=\"ONE\"/></add>"}, "is already there");
    refuses("the root", {path, story, "<remove sel=\"/Story\"/>"}, "the root element cannot be removed");
    refuses("broken XML of the mod", {path, "<A><B></A>", "<remove sel=\"/A/B\"/>"}, "closes nothing");
    gives("edit repairs broken XML", {path, "<A><B></A>", "<edit><find><![CDATA[<B>]]></find><put><![CDATA[<B/>]]></put></edit>"}, "<A><B/></A>");
    refuses("edit breaks XML", {path, "<A><B/></A>", "<edit><find><![CDATA[<B/>]]></find><put><![CDATA[<B>]]></put></edit>"}, "leave broken XML");
}

const std::string script = "require(\"Shared\")\n\nfunction Score(player)\n    return 1 -- function Ghost() end\nend\n\nlocal function Hidden() end\n";
const Files shared{{"Scripts/Library/Shared.lua", "function Flush() end\nHelper = function() end\nlocal t = { [\"end\"] = 1 }\n"}};

void scripts() {
    const std::string path = "Scripts/Story/One.lua";
    const std::string wrap = "local previous = Score\nfunction Score(p) return 2 * previous(p) end";
    gives("append wraps a function", {path, script, "<append replaces=\"Score\">" + wrap + "</append>"}, script + "do\n" + wrap + "\nend\n");
    gives("append from a file, over a library function", {path, script, "<append file=\"code/add.lua\" replaces=\"Flush\" adds=\"New\"/>",
        {shared[0], {"EAWR/Patches/code/add.lua", "function Flush() end\nfunction New() end\n"}}},
        script + "do\nfunction Flush() end\nfunction New() end\n\nend\n");
    gives("edit ignores spacing", {path, "a = {\r\n  \"One\",\r\n  \"Two\",\r\n}\r\n", "<edit><find>\n\"One\",\n\"Two\",</find><put>\"Two\",\n  \"Three\",</put></edit>"},
        "a = {\r\n  \"Two\",\r\n  \"Three\",\r\n}\r\n");
    gives("edit removes a line", {path, "a = {\n  \"One\",\n  \"Two\",\n}\n", "<edit><find>\"One\",</find><put/></edit>"}, "a = {\n  \"Two\",\n}\n");
    gives("edit closes a table", {path, "t = {\n { 1,\n -- next\n { 2 },\n}\n", "<edit><find>{ 1, -- next</find><put>{ 1 }, -- next</put></edit>"},
        "t = {\n { 1 }, -- next\n { 2 },\n}\n");
    gives("the text is already there", {path, "x = 2\n", "<edit><find>x = 1</find><put>x = 2</put></edit>"}, "x = 2\n");
    refuses("the text is gone", {path, script, "<edit><find>return 3</find><put>return 4</put></edit>"}, "the text 'return 3': expected 1, found 0");
    refuses("a function that is gone", {path, script, "<append replaces=\"Ghost\">function Ghost() end</append>"}, "the function to replace is gone: Ghost");
    refuses("a local function", {path, script, "<append replaces=\"Hidden\">function Hidden() end</append>"}, "is gone: Hidden");
    refuses("a function that exists with different code", {path, script, "<append adds=\"Score\">function Score() end</append>"},
        "exists with different code: Score");
    const std::string score = "function Score(player) return 1 end";
    const std::string same = "<append adds=\"Score\">" + score + "</append>";
    const std::string commented = "-- old\r" + score + "\n";
    gives("a lone CR does not end a Lua comment", {path, commented, same}, commented + "do\n" + score + "\nend\n");
    gives("the last definition matches despite comments and spacing", {path, "function Score() end\n" + script, same},
        "function Score() end\n" + script);
    refuses("the last definition differs", {path, script + "function Score() end", same}, "different code");
    refuses("two definitions in the append", {path, script, "<append adds=\"Score\">" + score + " " + score + "</append>"}, "already exists");
    refuses("only one exists", {path, script, "<append adds=\"Score New\">" + score + " function New() end</append>"}, "already exists");
    refuses("also runs code", {path, script, "<append adds=\"Score\">" + score + " run()</append>"}, "already exists");
    refuses("also replaces", {path, script, "<append adds=\"Score\" replaces=\"Score\">" + score + "</append>"}, "already exists");
    refuses("file local", {path, "local x, player = 1, 2\nfunction F() return player end",
        "<append adds=\"F\">function F() return player end</append>"}, "different code");
    refuses("string delimiters matter", {path, "function F() return [[\\n]] end",
        "<append adds=\"F\">function F() return \"\\n\" end</append>"}, "different code");
    refuses("short quotes differ", {path, "function F() return 'a' end",
        "<append adds=\"F\">function F() return \"a\" end</append>"}, "different code");
    const std::string both = "<append adds=\"Flush Helper\">function Flush() end --[[gap]] Helper=function() end</append>";
    const std::string other = "Scripts/Other/Shared.lua";
    const std::string flush = "<append adds=\"Flush\">function Flush() end</append>";
    const Mods hidden({{"stronger", {{shared[0].first, "function Other() end\n"}}},
                       {"submod", {{"EAWR/Patches/one.eawpatch", patch(path, flush)}}},
                       {"base", {{path, script}, shared[0]}}});
    expect(hidden.feature().state == vfs::PatchState::applied && !hidden.feature().identical_append
        && hidden.text(path) == script + "do\nfunction Flush() end\nend\n", "a hidden library cannot supply Flush");
    gives("both libraries match", {path, script, both, {shared[0], {other, shared[0].second}}}, script);
    refuses("one library differs", {path, script, both, {shared[0], {other, "function Flush() return 1 end\nHelper=function() end"}}},
        "different code: Flush");
    refuses("one library lacks a function", {path, script, both, {shared[0], {other, "function Flush() end"}}}, "different code: Helper");
    refuses("a silent replacement", {path, script, "<append>function Score() end</append>"}, "without listing it: Score");
    refuses("a name that is not in the code", {path, script, "<append adds=\"New\">x = 1</append>"}, "listed but not in the added code: New");
    refuses("code after a return", {path, "local t = {}\nreturn t\n", "<append>x = 1</append>"}, "ends with a return");
    refuses("open code", {path, script, "<append>if x then y = 1</append>"}, "not closed");
    refuses("an edit that opens a block", {path, script, "<edit><find>return 1</find><put>if x then return 1</put></edit>"}, "leave a block or bracket");
    refuses("a missing side file", {path, script, "<append file=\"none.lua\"/>"}, "has no Data/EAWR/Patches/none.lua");
    refuses("a side file outside the folder", {path, script, "<append file=\"../../Scripts/Story/One.lua\"/>"}, "has no Data/EAWR/Patches/");
    refuses("a compiled script", {path, "\x1bLua", "<append>x = 1</append>"}, "compiled script");
    gives("another text file", {"Resources/GuiDialog/GuiDialogs.rc", "// ROW 4,\n//   MORE\nROW 3\n",
        "<edit><find>// ROW 4, // MORE</find><put>ROW 4,\n  MORE</put></edit>"}, "ROW 4,\n  MORE\nROW 3\n");
}

// An insertion names the line it goes beside again, so its <find> still matches once the new line is there.
void insertions() {
    const std::string path = "Scripts/Story/One.lua", at = "EAWR/Patches/one.eawpatch";
    const std::string without = "t = {\n  \"One\",\n  \"Two\",\n}\n", with = "t = {\n  \"One\",\n  \"New\",\n  \"Two\",\n}\n";
    const std::string insert = "<edit><find>\"One\",</find><put>\"One\",\n  \"New\",</put></edit>";
    gives("an insertion", {path, without, insert}, with);
    gives("an insertion the mod already has", {path, with, insert}, with);
    const auto noted = [](const vfs::PatchFeature& feature) {
        return feature.notes.size() == 1 && feature.notes.front() == "scripts/story/one.lua: already there: \"One\", \"New\",";
    };
    const Mods updated({{"submod", {{at, patch(path, insert)}}}, {"mod", {{path, with}}}});
    expect(noted(updated.feature()), "a note says that the mod has it");
    const Mods both({{"high", {{at, patch(path, insert)}}}, {"low", {{at, patch(path, insert)}}}, {"mod", {{path, without}}}});
    expect(both.text(path) == with, "two submods with one insertion put it in once:\n" + both.text(path));
    expect(both.feature(0).notes.empty() && noted(both.feature(1)), "and a note says that the second found it there");
    gives("an insertion before a line", {path, with, "<edit><find>\"Two\",</find><put>\"New\", \"Two\",</put></edit>"}, with);
    // SMP-01: places that overlap count too, but only where one match is wanted: they cannot all be replaced.
    const auto pairs = [](const std::string& more, const std::string& put) { return "<edit" + more + "><find>Go() Go()</find><put>" + put + "</put></edit>"; };
    for (const auto& [run, found] : {std::pair{"Go()\nGo()\nGo()\n", "2"}, std::pair{"Go()\n Go()\n\n\tGo()\nGo()\nGo()\nGo()\n", "3"}, std::pair{"x = 1\nGo() Go() Go()\nx = 1\n", "2"}})
        refuses("two equal lines in a longer run", {path, run, pairs("", "Stop()")}, std::string("expected 1, found ") + found);
    refuses("the same with matches=1", {path, "Go()\nGo()\nGo()\n", pairs(" matches=\"1\"", "Stop()")}, "expected 1, found 2");
    refuses("places that share more than one line", {path, "Go()\nGo()\nGo()\nGo()\nGo()\n", "<edit><find>Go() Go() Go()</find><put>Stop()</put></edit>"}, "expected 1, found 3");
    refuses("places that share a part of the text", {path, "a b a b a\n", "<edit><find>a b a</find><put>c</put></edit>"}, "expected 1, found 2");
    refuses("places inside one word", {path, "x = 111\n", "<edit><find>11</find><put>2</put></edit>"}, "expected 1, found 2");
    gives("a run of just that length", {path, "x = 1\nGo()\nGo()\nx = 1\n", pairs("", "Stop()")}, "x = 1\nStop()\nx = 1\n");
    gives("a longer run with its neighbour", {path, "x = 1\nGo()\nGo()\nGo()\n", "<edit><find>x = 1 Go() Go()</find><put>Stop()</put></edit>"}, "Stop()\nGo()\n");
    gives("all places that do not overlap", {path, "Go()\nGo()\nGo()\nGo()\nGo()\n", pairs(" matches=\"all\"", "Stop()")}, "Stop()\nStop()\nGo()\n");
    gives("all, with one place that does not overlap", {path, "Go()\nGo()\nGo()\n", pairs(" matches=\"all\"", "Stop()")}, "Stop()\nGo()\n");
    gives("a number of places that do not overlap", {path, "Go()\nGo()\nGo()\nGo()\nGo()\n", pairs(" matches=\"2\"", "Stop()")}, "Stop()\nStop()\nGo()\n");
    // SMP-03: every place lies in the wanted text.
    gives("one more equal line that is there already", {path, "x = 1\nGo()\nGo()\nGo()\n", pairs("", "Go() Go() Go()")}, "x = 1\nGo()\nGo()\nGo()\n");
    refuses("a place beside the wanted text", {path, "a b a b a\n", "<edit><find>a b a</find><put>a b a b</put></edit>"}, "expected 1, found 2");
    gives("an insertion that one of two places has", {path, "a = { 1, 2, 9 }\nb = { 1, 3 }\n", "<edit matches=\"2\"><find>{ 1,</find><put>{ 1, 2,</put></edit>"},
        "a = { 1, 2, 9 }\nb = { 1, 2, 3 }\n");
    refuses("an insertion beside a line that stands twice", {path, with + with, insert}, "expected 1, found 2");
}

// A few bytes of patch can double a text again and again: the feature fails, the program goes on.
void limits() {
    const auto times = [](const int count, const std::string& text) {
        std::string out;
        for (int at = 0; at < count; ++at) out += text;
        return out;
    };
    const std::string text = "Resources/A.rc", xml = "Xml/A.xml", lua = "Scripts/A.lua";
    const std::string twice = "<edit matches=\"all\"><find>a</find><put>b b</put></edit><edit matches=\"all\"><find>b</find><put>a a</put></edit>";
    expect(patch(text, times(20, twice)).size() < 2500, "a small patch");
    gives("ten times double", {text, "a", times(5, twice)}, times(1023, "a ") + "a");
    refuses("forty times double", {text, "a", times(20, twice)}, "Resources/A.rc, change 21 (edit): more than 1000000 matches");
    refuses("a long text in many places", {text, "a", times(5, twice) + "<edit matches=\"all\"><find>a</find><put>" + times(100000, "c") + "</put></edit>"},
        "change 11 (edit): the merged file would be larger than 64 MB");
    refuses("elements", {xml, "<L><F/></L>", times(40, "<replace sel=\"/L/F\" matches=\"all\"><F/><F/></replace>")}, "more than 1000000 elements");
    refuses("a long value in many tags", {xml, "<L><F/></L>", times(10, "<replace sel=\"/L/F\" matches=\"all\"><F/><F/></replace>")
        + "<set sel=\"/L/F\" matches=\"all\" value=\"" + times(100000, "c") + "\"/>"}, "change 11 (set): the merged file would be larger than 64 MB");
    refuses("words of a script", {lua, "a", times(5, twice) + "<edit matches=\"all\"><find>a</find><put>" + times(1000, "()") + "</put></edit>"}, "more than 1000000 words");
    refuses("a search without end", {text, times(500000, "a "), "<edit><find>" + times(20000, "a ") + "b</find><put>c</put></edit>"},
        "change 1 (edit): the text to find repeats itself too often in this file");
    std::string files;
    Files mod;
    for (int at = 0; at < 6; ++at) {
        mod.emplace_back("Resources/" + std::to_string(at) + ".rc", times(1000, "a "));
        files += (files.empty() ? "" : "|") + mod.back().first;
    }
    const Mods many({{"submod", {{"EAWR/Patches/one.eawpatch", patch(files, "<edit matches=\"all\"><find>a</find><put>" + times(60000, "c") + "</put></edit>")}}}, {"mod", mod}});
    expect(many.feature().problem.find("the merged files of this feature would be larger than 256 MB together") != std::string::npos,
        "many files of one feature: \"" + many.feature().problem + "\"");

    // One note for one change, however many places it finds and however long its address is.
    const std::string one = "EAWR/Patches/one.eawpatch", blanks = times(2000, " "), list = "<L>" + times(1000, "<F>1</F>") + "</L>";
    const auto set = [&](const std::string& old, const std::string& value) {
        return patch(xml, "<set sel=\"/L/F[" + blanks + ".='" + old + "']\" value=\"" + value + "\" matches=\"all\"/>");
    };
    const auto one_note = [&](const vfs::PatchFeature& feature, const std::string& wanted, const std::string& what) {
        expect(feature.state == vfs::PatchState::applied && feature.notes.size() == 1 && feature.notes.front() == wanted,
            what + ": " + std::to_string(feature.notes.size()) + " notes, " + feature.problem
                + (feature.notes.empty() ? "" : "the first \"" + feature.notes.front().substr(0, 200) + "\""));
    };
    const Mods same({{"submod", {{one, set("1", "1")}}}, {"mod", {{xml, list}}}});
    one_note(same.feature(), "xml/a.xml: already there: /L/F[ .='1'] (1000 places)", "a value that is already in many places");
    const Mods moved({{"submod", {{one, set("0", "1")}}}, {"mod", {{xml, list}}}});
    one_note(moved.feature(), "xml/a.xml: already there: /L/F[ .='0'] (1000 places)", "many rows that already have the new value");
    const Mods over({{"high", {{one, set("2", "3")}}}, {"low", {{one, set("1", "2")}}}, {"mod", {{xml, list}}}});
    one_note(over.feature(1), "xml/a.xml: /L/F[ .='2']: replaces '2' and 999 more, set by an earlier patch", "many values of a weaker submod");
    const Mods noisy({{"submod", {{one, patch(xml, times(1500, "<set sel=\"/L/F\" value=\"1\"/>") + "<set sel=\"/L/F\" value=\"2\"/>")}}},
        {"mod", {{xml, "<L><F>1</F></L>"}}}});
    expect(noisy.feature().state == vfs::PatchState::applied && noisy.text(xml) == "<L><F>2</F></L>", "many notes do not stop a feature: " + noisy.feature().problem);
    expect(noisy.feature().notes.size() == 1001 && noisy.feature().notes.back() == "more than 1000 notes, the others are left out",
        "but their number has an end: " + std::to_string(noisy.feature().notes.size()));
}

void encodings() {
    refuses("text for a file that is not UTF-8", {"Xml/A.xml", "<A><B>\xe9</B><C>1</C></A>", "<set sel=\"/A/C\" value=\"\xc3\xa9\"/>"}, "only plain ASCII");
    gives("plain text in a file that is not UTF-8", {"Xml/A.xml", "<A><B>\xe9</B><C>1</C></A>", R"(<set sel="/A/C" value="2"/>)"}, "<A><B>\xe9</B><C>2</C></A>");
    refuses("UTF-16", {"Xml/A.xml", std::string("\xff\xfe<\0A\0", 6), R"(<set sel="/A" value="2"/>)"}, "UTF-16");
    // Numbers that stand for no character: XML has no reference to them, and UTF-8 no bytes for them.
    const std::string xml = "Xml/A.xml", text = "<A><V>1</V></A>";
    refuses("a surrogate number", {xml, text, R"(<set sel="/A/V" value="&#xD800;"/>)"}, "line 2: &#xD800; is a surrogate number, which stands for no character");
    refuses("the last surrogate number, decimal", {xml, text, "\n<set sel=\"/A/V\"\n value=\"a&#57343;\"/>"}, "line 4: &#57343; is a surrogate number");
    refuses("a surrogate number with zeros", {xml, text, R"(<set sel="/A/V" value="&#x0000dbff;"/>)"}, "line 2: &#x0000dbff; is a surrogate number");
    refuses("a surrogate number in an added element", {xml, text, "<add sel=\"/A\"><W>\n&#xDC00;</W></add>"}, "line 3: &#xDC00; is a surrogate number");
    refuses("a surrogate number after a comment", {xml, text, "<edit><find>1</find><put><!-- x -->&#xD800;</put></edit>"}, "line 2: &#xD800; is a surrogate number");
    gives("the numbers beside the surrogates", {xml, text, R"(<set sel="/A/V" value="&#xD7FF;&#xE000;&#x10FFFF;"/>)"},
        "<A><V>\xed\x9f\xbf\xee\x80\x80\xf4\x8f\xbf\xbf</V></A>");
    gives("a surrogate number in a comment", {xml, text, R"(<!-- &#xD800; --><set sel="/A/V" value="2"/>)"}, "<A><V>2</V></A>");
    gives("a surrogate number of the mod itself", {xml, "<A><B>&#xD800;</B><V>1</V></A>", R"(<set sel="/A/V" value="2"/>)"}, "<A><B>&#xD800;</B><V>2</V></A>");
    gives("the smallest characters of three and four bytes", {xml, text, "<set sel=\"/A/V\" value=\"\xe0\xa0\x80\xf0\x90\x80\x80\"/>"},
        "<A><V>\xe0\xa0\x80\xf0\x90\x80\x80</V></A>");
    for (const auto& [name, bytes] : {std::pair{"the first surrogate", "\xed\xa0\x80"}, std::pair{"the last surrogate", "\xed\xbf\xbf"},
             std::pair{"three bytes for a character of two", "\xe0\x9f\xbf"}, std::pair{"four bytes for a character of three", "\xf0\x8f\xbf\xbf"},
             std::pair{"a number above the last character", "\xf4\x90\x80\x80"}})
        refuses(std::string("bytes of ") + name, {xml, text, std::string("<set sel=\"/A/V\" value=\"") + bytes + "\"/>"}, "the patch file is not UTF-8");
}

// For the views of the launcher: what each feature changed, and whose value it took over.
void who_changed_what() {
    const std::string path = "Xml/A.xml", at = "EAWR/Patches/", canonical = "data/xml/a.xml";
    const std::string text = "<L><A>1</A><U Name=\"x\"><B>1</B></U><U Name=\"y\"><B k=\"1\">1</B></U><R>old</R></L>";
    const auto edits = [&](const std::string& low, const std::string& high) {
        const Mods mods({{"high", {{at + "one.eawpatch", patch(path, high)}}}, {"mods:low", {{at + "tray.eawpatch", patch(path, low)}}}, {"mod", {{path, text}}}});
        expect(mods.feature(0).state == vfs::PatchState::applied && mods.feature(1).state == vfs::PatchState::applied,
            "both apply: " + mods.feature(0).problem + mods.feature(1).problem);
        return mods.feature(1).edits;
    };
    const auto names = [](const vfs::PatchEdit& edit) {
        std::string out;
        for (const auto& take : edit.replaces) out += (out.empty() ? "" : " ") + take.feature;
        return out;
    };
    struct Wanted { std::string path, action, place, before, after, replaces; };
    const auto is = [&](const std::vector<vfs::PatchEdit>& found, const Wanted& wanted, const std::string& what) {
        const bool same = found.size() == 1 && found[0].path == canonical && found[0].action == wanted.action && found[0].place == wanted.place
            && found[0].before == wanted.before && found[0].after == wanted.after && names(found[0]) == wanted.replaces;
        expect(same, what + (found.empty() ? ": no edit" : ": " + found[0].action + '|' + found[0].place + '|' + found[0].before + '|' + found[0].after
            + '|' + names(found[0])));
    };
    const std::string set_a = R"(<set sel="/L/A" value="2"/>)", taken = "mods:low:tray";
    is(edits(set_a, R"(<set sel="/l/a" value="3"/>)"), {{}, "set", "/l/a", "2", "3", taken}, "a value of a weaker submod");
    is(edits(set_a, R"(<set sel="/L/U[@Name='x']/B" value="3"/>)"), {{}, "set", "/L/U[@Name='x']/B", "1", "3", {}}, "another value of the file");
    expect(edits(set_a, set_a).empty(), "a value that is already there is no change");
    is(edits(R"(<set sel="/L/U[@Name='x']/B" value="2"/>)", R"(<set sel="/L/U/B" matches="2" value="3"/>)"),
        {{}, "set", "/L/U/B", "2", "3", taken}, "one of two places");
    is(edits(R"(<set sel="/L/U[@Name='y']/B/@k" value="2"/>)", R"(<set sel="/L/U[@Name='y']/B" value="3"/>)"),
        {{}, "set", "/L/U[@Name='y']/B", "1", "3", {}}, "an attribute is not the value");
    is(edits(R"(<set sel="/L/R[.='old']" value="new"/>)", R"(<set sel="/L/R" value="3"/>)"), {{}, "set", "/L/R", "new", "3", taken}, "a row found by its old value");
    is(edits(R"(<set sel="/L/Q" value="2" create="yes"/>)", R"(<set sel="/L/Q" value="3"/>)"), {{}, "set", "/L/Q", "2", "3", taken}, "a value the weaker one made");
    is(edits("<replace sel=\"/L/R\"><R>2</R></replace>", R"(<set sel="/L/R" value="3"/>)"), {{}, "set", "/L/R", "2", "3", taken}, "one feature, another action");
    is(edits(R"(<set sel="/L/U[@Name='x']/B" value="2"/>)", R"(<remove sel="/L/U[@Name='x']"/>)"),
        {{}, "remove", "/L/U[@Name='x']", "<U Name=\"x\"><B>2</B></U>", {}, taken}, "a removed element with a set value");
    is(edits(set_a, "<replace sel=\"/L/R\"><R>2</R></replace>"), {{}, "replace", "/L/R", "<R>old</R>", "<R>2</R>", {}}, "a replaced element nobody touched");
    is(edits(set_a, "<add sel=\"/L\"><N>1</N></add>"), {{}, "add", "/L", {}, "<N>1</N>", {}}, "an added element");
    is(edits(set_a, "<edit><find>old</find><put>new</put></edit>"), {{}, "edit", {}, "old", "new", {}}, "a text");

    // Three submods, weakest first: whose values the last change of the strongest took over, each with the value it found.
    const auto taken_by = [&](const std::string& low, const std::string& mid, const std::string& high) {
        const Mods mods({{"high", {{at + "h.eawpatch", patch(path, high)}}}, {"mid", {{at + "m.eawpatch", patch(path, mid)}}}, {"low", {{at + "l.eawpatch", patch(path, low)}}}, {"mod", {{path, text}}}});
        std::string out;
        for (std::size_t i = 0; i < 3; ++i) if (!mods.feature(i).problem.empty()) out += mods.feature(i).problem;
        const auto changes = mods.feature(2).edits;
        if (changes.empty()) return out + "no edit";
        for (const auto& take : changes.back().replaces) out += (out.empty() ? "" : " ") + take.feature + '=' + take.before;
        return out;
    };
    const auto taken_is = [&](const std::string& got, const std::string& wanted, const std::string& what) { expect(got == wanted, what + ": \"" + got + "\""); };
    const std::string a3 = R"(<set sel="/L/A" value="3"/>)", x2 = R"(<set sel="/L/U[@Name='x']/B" value="2"/>)", y4 = R"(<set sel="/L/U[@Name='y']/B" value="4"/>)";
    const auto text_edit = [](const std::string& find, const std::string& put) { return "<edit><find><![CDATA[" + find + "]]></find><put><![CDATA[" + put + "]]></put></edit>"; };
    taken_is(taken_by(set_a, "<replace sel=\"/L/A\"><A>5</A></replace>", a3), "mid:m=5", "the last one is named, also when it replaced the element");
    taken_is(taken_by(set_a, text_edit("<A>2</A>", "<A>5</A>"), a3), "mid:m=5", "and when it changed the text");
    taken_is(taken_by(set_a, y4, text_edit("<A>2</A>", "<A>5</A>")), "low:l=<A>2</A>", "a text over a value");
    taken_is(taken_by(set_a, x2, text_edit("<A>2</A>", "")), "low:l=<A>2</A>", "a text that goes");
    taken_is(taken_by(set_a, text_edit("<A>2</A><U Name=\"x\"><B>1</B>", "<A>2</A><U Name=\"x\"><B>7</B>"), a3), "low:l=2", "the text around a change is not changed");
    taken_is(taken_by(set_a, y4, text_edit("<A>2</A><U Name=\"x\"><B>1</B>", "<A>2</A><U Name=\"x\"><B>7</B>")), "", "nor is it taken over");
    taken_is(taken_by(x2, text_edit("<A>1</A><U Name=\"x\"><B>2</B></U>", "<U Name=\"x\"><B>2</B></U><A>4</A>"), R"(<set sel="/L/U[@Name='x']/B" value="3"/>)"), "", "a text that moved has no certain owner");
    taken_is(taken_by(x2, y4, R"(<set sel="/L/U/B" matches="2" value="3"/>)"), "low:l=2 mid:m=4", "one value each of two submods");
    taken_is(taken_by(x2, y4, "<remove sel=\"/L/U\" matches=\"2\"/>"), "low:l=<U Name=\"x\"><B>2</B></U> mid:m=<U Name=\"y\"><B k=\"1\">4</B></U>", "two removed elements");
    taken_is(taken_by(R"(<set sel="/L/A" value=""/>)", y4, a3), "low:l=", "a value that was made empty");
    taken_is(taken_by("<add sel=\"/L\"><N>1</N></add>", y4, "<remove sel=\"/L/N\"/>"), "low:l=<N>1</N>", "an added element that goes");
    taken_is(taken_by("<add sel=\"/L/R\" pos=\"before\"><N>1</N></add>", set_a, "<remove sel=\"/L/R\"/>"), "", "an added neighbour");
    taken_is(taken_by(set_a, R"(<set sel="/L/A" value="1"/>)", a3), "", "a value that is the mod's own again");
    taken_is(taken_by("<remove sel=\"/L/R\"/>" + set_a, "<add sel=\"/L/A\" pos=\"before\"><Q>9</Q></add>", a3), "low:l=2", "the places move with the text");

    // The last of many removed rows holds a value of a weaker submod.
    for (const int count : {100, 5000}) {
        std::string rows = "<L>";
        for (int row = 1; row < count; ++row) rows += "<R>1</R>";
        const Mods many({{"high", {{at + "one.eawpatch", patch(path, "<remove sel=\"/L/R\" matches=\"all\"/>")}}},
            {"mods:low", {{at + "tray.eawpatch", patch(path, R"(<set sel="/L/R[.='last']" value="2"/>)")}}}, {"mod", {{path, rows + "<R>last</R></L>"}}}});
        const auto found = many.feature(1).edits;
        expect(found.size() == 1 && names(found[0]) == taken && many.text(path) == "<L></L>",
            std::to_string(count) + " matches: one change, by \"" + (found.empty() ? "" : names(found[0])) + "\"");
    }

    const std::string lua = "Scripts/A.lua", wrap = "<append replaces=\"F\">function F() end</append>";
    const Mods scripts({{"mod+", {{at + "a.eawpatch", patch(lua, wrap)}, {at + "b.eawpatch", patch(lua, wrap)}, {at + "c.eawpatch", patch(path, set_a)}}},
        {"mod", {{lua, "function F() end\n"}, {path, text}}}});
    expect(scripts.feature(1).edits.size() == 1 && scripts.feature(1).edits[0].place == "F" && names(scripts.feature(1).edits[0]) == "mod+:a",
        "two features stand before one function");
    const auto wrapped = [&](const std::string& name) { return "<append replaces=\"" + name + "\">function " + name + "() end</append>"; };
    const Mods both({{"mod+", {{at + "a.eawpatch", patch(lua, wrapped("F"))}, {at + "b.eawpatch", patch(lua, wrapped("G"))},
        {at + "c.eawpatch", patch(lua, "<append replaces=\"F G\">function F() end function G() end</append>")}}}, {"mod", {{lua, "function F() end\nfunction G() end\n"}}}});
    expect(both.feature(2).edits.size() == 1 && names(both.feature(2).edits[0]) == "mod+:b mod+:a", "one code over two functions: " + both.feature(2).problem);
    expect(scripts.feature(0).merged.empty() && scripts.feature(1).merged.size() == 1
        && *scripts.feature(1).merged.at("data/scripts/a.lua") == scripts.text(lua), "the last feature of a submod has the merged file");
    expect(scripts.feature(2).merged.size() == 1, "and another file its own");
}

void several_submods() {
    const std::string path = "Xml/GameConstants.xml", at = "EAWR/Patches/one.eawpatch";
    const auto range = [&](const std::string& value) { return Files{{at, patch(path, "<set sel=\"/GameConstants/Range\" old=\"2000\" value=\"" + value + "\"/>")}}; };
    const Mods both({{"high", range("900")}, {"low", range("750")}, {"mod", {{path, constants}}}});
    expect(both.text(path).find("<Range>900</Range>") != std::string::npos, "the higher submod wins one value");
    expect(both.feature(0).layer_id == "low" && both.feature(1).layer_id == "high", "the weaker submod is merged first");
    expect(both.feature(1).notes.size() == 1 && both.feature(1).notes.front().find("replaces '750'") != std::string::npos, "and a note says so");

    const Mods stale({{"high", {{at, patch(path, "<set sel=\"/GameConstants/Range\" old=\"1500\" value=\"900\"/>")}}}, {"low", range("750")}, {"mod", {{path, constants}}}});
    expect(stale.feature(1).problem.find("expected the value '1500', found '2000' in the mod and '750' from an earlier patch") != std::string::npos,
        "a value that fits neither names both: " + stale.feature(1).problem);

    const Mods side_by_side({{"high", {{at, patch(path, "<set sel=\"/GameConstants/Empty\" value=\"1\"/>")}}}, {"low", range("750")}, {"mod", {{path, constants}}}});
    expect(side_by_side.text(path).find("<Range>750</Range>") != std::string::npos
        && side_by_side.text(path).find("<Empty>1</Empty>") != std::string::npos, "two submods change one file");

    const std::string own = "<GameConstants><Range>1</Range></GameConstants>";
    const Mods hidden({{"high", {{path, own}}}, {"low", range("750")}, {"mod", {{path, constants}}}});
    expect(hidden.text(path) == own, "a full copy in a stronger mod wins over a patch below it");
    expect(hidden.feature().state == vfs::PatchState::applied && hidden.feature().notes.size() == 1, "and a note says so");
    const auto rows = hidden.files->candidates("data/xml/gameconstants.xml");
    expect(rows && rows.value().size() == 2, "both copies stay candidates");

    const Mods wrong({{"high", {{at, patch(path, "<remove sel=\"/GameConstants/Gone\"/>")}, {"EAWR/Patches/two.eawpatch", range("5").front().second}}}, {"mod", {{path, constants}}}});
    expect(wrong.feature(0).state == vfs::PatchState::failed && wrong.feature(1).state == vfs::PatchState::applied
        && wrong.text(path).find("<Range>5</Range>") != std::string::npos, "one feature that does not fit leaves the others");
}

// Every way to read a merged file gives the merged bytes, and nothing points a reader at the file on disk.
void every_reader() {
    const std::string path = "Xml/GameConstants.xml";
    const Mods mods({{"submod", {{"EAWR/Patches/one.eawpatch", patch(path, "<set sel=\"/GameConstants/Range\" value=\"1234567890\"/>")}}}, {"mod", {{path, constants}}}});
    const Mods stock({{"submod", {}}, {"mod", {{path, constants}}}});
    const auto& files = *mods.files;
    const auto merged = mods.text(path);
    const auto record = files.stat("data/xml/gameconstants.xml");
    expect(record && record.value().size == merged.size() && record.value().layer_id == "mod", "the record keeps its mod and has the merged size");
    if (!record) return;
    const auto as_text = [](const eawr::core::Result<std::vector<std::byte>>& bytes) {
        return bytes ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string{};
    };
    expect(as_text(files.open(record.value())) == merged, "a candidate read");
    expect(as_text(files.open_prefix("data/xml/gameconstants.xml", 20)) == merged.substr(0, 20), "a prefix read");
    std::string chunks;
    std::array<std::byte, 7> buffer{};
    const auto read = files.read_chunks(record.value(), buffer, [&](const std::span<const std::byte> piece) {
        chunks.append(reinterpret_cast<const char*>(piece.data()), piece.size());
    });
    expect(read && chunks == merged, "a chunked read");
    expect(!files.read_location(record.value()) && !files.open_range(record.value()) && !files.source_stamp(record.value()), "no native location");
    expect(files.view_identity() != stock.files->view_identity(), "another view identity");
    expect(stock.files->patch_features().empty(), "a mount without patches has no features");

    auto view = vfs::Vfs::preparation_view(mods.files, {});
    expect(static_cast<bool>(view), "a sealed view");
    if (!view) return;
    expect(as_text(view.value().open("data/xml/gameconstants.xml")) == merged, "the multiplayer view reads the merged bytes");
    const auto sealed = view.value().seal_content();
    expect(sealed && sealed.value().size() == 1, "and agrees on them");
    expect(as_text(view.value().open("data/xml/gameconstants.xml")) == merged, "also once sealed");
    expect(view.value().patch_features().size() == 1, "and knows the features");
}

void switched_off() {
    const std::string path = "Xml/GameConstants.xml";
    const Files submod{{"EAWR/Patches/Queue.eawpatch", patch(path, "<remove sel=\"/GameConstants/Gone\"/>")}};
    vfs::skip_patch_features({"QUEUE"});
    const Mods mods({{"submod", submod}, {"mod", {{path, constants}}}});
    vfs::skip_patch_features({});
    expect(mods.feature().state == vfs::PatchState::skipped && mods.feature().name == "queue", "a feature is left out by name");
    expect(mods.text(path) == constants, "and changes nothing");

    // Two submods may give a feature the same name: with its submod in front, only that one is left out.
    const std::string at = "EAWR/Patches/Constants.eawpatch";
    const std::vector<std::pair<std::string, Files>> layers{{"mods:High", {{at, patch(path, "<set sel=\"/GameConstants/Range\" value=\"750\"/>")}}},
        {"mods:Low", {{at, patch(path, "<remove sel=\"/GameConstants/Gone\"/>")}}}, {"mod", {{path, constants}}}};
    const auto states = [&](const std::string& skip) {
        vfs::skip_patch_features({skip});
        const Mods left(layers);
        vfs::skip_patch_features({});
        return std::pair(left.feature(0).state, left.feature(1).state); // the weaker submod first
    };
    using enum vfs::PatchState;
    expect(states("none") == std::pair(failed, applied), "one of two features with one name does not fit");
    expect(states("mods:Low:constants") == std::pair(skipped, applied), "leaving it out keeps the other submod's feature");
    expect(states("MODS:high:Constants") == std::pair(failed, skipped), "and the other way round");
    expect(states("Constants") == std::pair(skipped, skipped), "a bare name leaves out both");
}

// The game refuses to start with a feature that does not fit; a tool reports it and goes on.
void start_gate() {
    const std::string root = (fs::temp_directory_path() / ("eawr-patch-gate-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    const auto write = [&](const std::string& path, const std::string& text) {
        fs::create_directories((fs::path(root) / path).parent_path());
        std::ofstream(fs::path(root) / path, std::ios::binary) << text;
    };
    write("mod/Scripts/A.lua", "x = 1\n");
    write("mod/Xml/A.xml", "<A><V>1</V></A>");
    write("submod/EAWR/Patches/good.eawpatch", patch("Xml/A.xml", "<set sel=\"/A/V\" value=\"2\"/>"));
    write("submod/EAWR/Patches/code.eawpatch", patch("Scripts/A.lua", "<append>y = = 1</append>"));
    write("submod/EAWR/Patches/gone.eawpatch", patch("Xml/A.xml", "<remove sel=\"/A/W\"/>"));
    const std::array specs{vfs::MountSpec{.layer_id = "submod", .data_root = fs::path(root) / "submod", .loose_logical_prefix = "data", .active_archives = {}},
        vfs::MountSpec{.layer_id = "mod", .data_root = fs::path(root) / "mod", .loose_logical_prefix = "data", .active_archives = {}}};
    expect(static_cast<bool>(vfs::Vfs::mount(specs)), "a tool mounts mods with a feature that does not fit");
    vfs::refuse_unfit_patches([](const std::string&, const std::string& text) {
        return text.find("= =") == std::string::npos ? std::string{} : std::string("line 3: unexpected symbol");
    });
    const auto refused = vfs::Vfs::mount(specs);
    expect(!refused && refused.error().code == vfs::diagnostic_codes::patch_unfit
        && refused.error().message.find("\"code\" of submod: scripts/a.lua: the merged script does not compile: line 3") != std::string::npos
        && refused.error().message.find("\"gone\" of submod") != std::string::npos
        && refused.error().message.find("\"good\"") == std::string::npos, "the game names every feature that does not fit");
    const auto unfit = vfs::refused_patch_features();
    expect(unfit.size() == 2 && unfit[0].name == "code" && unfit[1].name == "gone", "and lists them for the launcher");
    vfs::skip_patch_features({"code", "gone"});
    const auto started = vfs::Vfs::mount(specs);
    expect(vfs::refused_patch_features().empty(), "a mount that goes through clears the list");
    expect(started && started.value().patch_features().size() == 3, "and starts without them once they are switched off");
    vfs::skip_patch_features({});

    // What the launcher does with that list: another submod's feature of the same name fits and stays.
    write("other/EAWR/Patches/gone.eawpatch", patch("Xml/A.xml", "<set sel=\"/A/V\" value=\"3\"/>"));
    const std::array both{vfs::MountSpec{.layer_id = "other", .data_root = fs::path(root) / "other", .loose_logical_prefix = "data", .active_archives = {}}, specs[0], specs[1]};
    expect(!vfs::Vfs::mount(both), "two submods with one name, and one of the two does not fit");
    std::vector<std::string> ids;
    for (const auto& feature : vfs::refused_patch_features()) ids.push_back(feature.id());
    expect(ids == std::vector<std::string>{"submod:code", "submod:gone"}, "the list names the submod too");
    vfs::skip_patch_features(ids);
    const auto without = vfs::Vfs::mount(both);
    expect(without && without.value().patch_features().back().layer_id == "other"
        && without.value().patch_features().back().state == vfs::PatchState::applied, "only the features on the list are left out");
    vfs::skip_patch_features({});
    vfs::refuse_unfit_patches(nullptr);
    eawr::testing::remove_temp_directory(root);
}

// SMP-18: an edited full copy becomes a patch file, and merging that gives the edited copy back.
struct Drafted { vfs::PatchDraft draft; std::string merged; };
Drafted drafted(const std::string& path, const std::string& base, const std::string& edited, const Files& more = {}) {
    Files own{{path, edited}};
    const Mods copies({{"submod", own}, {"mod", {{path, base}}}, {"lower", more}});
    Drafted out{copies.files->draft_patch("data/" + path, "submod"), {}};
    const Mods patched({{"submod", {{"EAWR/Patches/made.eawpatch", out.draft.text}}}, {"mod", {{path, base}}}, {"lower", more}});
    out.merged = patched.text(path);
    if (out.draft.problem.empty()) expect(patched.feature().problem.empty(), "a drafted patch applies: " + patched.feature().problem + "\n" + out.draft.text);
    return out;
}
std::size_t count(const std::string& text, const std::string& part) {
    std::size_t found = 0;
    for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++found;
    return found;
}
std::string squeezed(const std::string& text) {
    std::string out;
    for (const char c : text) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
    return out;
}

void drafts() {
    // A line inside a run of equal lines, at every place of it, alone and with a second one.
    for (std::size_t length = 3; length <= 6; ++length) for (std::size_t first = 0; first <= length; ++first) for (std::size_t second = first; second <= length; ++second) {
        const auto script = [&](const bool edited) {
            std::string out = "function F1()\n";
            for (std::size_t at = 0; at <= length; ++at) {
                if (edited && at == first) out += " y = 6\n";
                if (edited && at == second && second != first) out += " z = 7\n";
                if (at < length) out += " Sleep(1)\n";
            }
            return out + "end\nfunction F2()\n Go()\nend\n";
        };
        const auto made = drafted("Scripts/Run.lua", script(false), script(true));
        expect(made.draft.problem.empty() && squeezed(made.merged) == squeezed(script(true)), "new lines at " + std::to_string(first) + " and " + std::to_string(second) + " of "
            + std::to_string(length) + " equal lines: " + made.draft.problem + "\n" + made.merged);
    }
    { // a line less, another line, and a run that is the whole file
        const std::string run = " Sleep(1)\n Sleep(1)\n Sleep(1)\n Sleep(1)\n";
        const auto base = "function F1()\n" + run + "end\n";
        for (const std::string edited : {"function F1()\n Sleep(1)\n Sleep(1)\n Sleep(1)\nend\n", "function F1()\n Sleep(1)\n Sleep(1)\n Sleep(2)\n Sleep(1)\nend\n"}) {
            const auto made = drafted("Scripts/Run.lua", base, edited);
            expect(made.draft.problem.empty() && squeezed(made.merged) == squeezed(edited), "a run with a line changed: " + made.draft.problem + "\n" + made.merged);
        }
        const auto whole = drafted("Resources/Run.rc", run, " Sleep(1)\n Sleep(1)\n y = 6\n Sleep(1)\n Sleep(1)\n");
        expect(whole.draft.problem.empty() && squeezed(whole.merged) == "Sleep(1)Sleep(1)y=6Sleep(1)Sleep(1)", "a run that is the whole file: " + whole.draft.problem + "\n" + whole.merged);
    }
    { // a long run
        std::string half;
        for (int at = 0; at < 1000; ++at) half += " Sleep(1)\n";
        const auto script = [&](const std::string& middle) { return "function F1()\n" + half + middle + half + "end\n"; };
        const auto made = drafted("Scripts/Long.lua", script(""), script(" y = 6\n"));
        expect(made.draft.problem.empty() && squeezed(made.merged) == squeezed(script(" y = 6\n")), "a line inside 2000 equal lines: " + made.draft.problem);
    }
    { // Nearby insertions leave only a repeated end below the last change.
        const std::string head = "function Alpha()\n Sleep(1)\n Go()\nend\nfunction Beta()\n";
        const auto base = head + " Sleep(1)\n Attack(target)\nend\n";
        const std::string tail = " Sleep(1)\n Scan()\n Attack(target)\n Report()\nend\n";
        const auto two = drafted("Scripts/Near.lua", base, head + tail);
        expect(two.draft.problem.empty() && two.merged == head + tail, "two nearby Lua edits: " + two.draft.problem + "\n" + two.merged);
        const auto edited = head + " Prepare()\n" + tail;
        const auto three = drafted("Scripts/Near.lua", base, edited);
        expect(three.draft.problem.empty() && three.merged == edited, "three nearby Lua edits: " + three.draft.problem + "\n" + three.merged);
    }
    const std::string constants = "<?xml version=\"1.0\"?>\r\n<GameConstants>\r\n\t<!-- queue -->\r\n\t<Max_Build_Queue> 5 </Max_Build_Queue>\r\n"
        "\t<Range>2000</Range>\r\n\t<Old>1</Old>\r\n</GameConstants>\r\n";
    {
        const auto made = drafted("Xml/Constants.xml", constants,
            "<GameConstants>\n  <Range>2000</Range>\n  <New>a &amp; b</New>\n  <Max_Build_Queue>15</Max_Build_Queue>\n</GameConstants>\n");
        expect(made.draft.problem.empty() && made.draft.changes == 3 && made.draft.base_layer == "mod", "values, new and removed tags: " + made.draft.problem);
        expect(made.draft.text.find("<file path=\"Xml/Constants.xml\">") != std::string::npos
            && made.draft.text.find("<set sel=\"/GameConstants/Max_Build_Queue\" old=\"5\" value=\"15\"/>") != std::string::npos
            && made.draft.text.find("<set sel=\"/GameConstants/New\" value=\"a &amp; b\" create=\"yes\"/>") != std::string::npos
            && made.draft.text.find("<remove sel=\"/GameConstants/Old\"/>") != std::string::npos, "it says so in the short form:\n" + made.draft.text);
        expect(made.merged.find("\t<Max_Build_Queue>15</Max_Build_Queue>\r\n") != std::string::npos && made.merged.find("<!-- queue -->") != std::string::npos,
            "the rest of the file stays as the mod has it");
    }
    {
        const std::string story = "<Story>\n\t<Event Name=\"A\">\n\t\t<Type>X</Type>\n\t\t<Param>1</Param>\n\t</Event>\n"
            "\t<Event Name=\"B\">\n\t\t<Type>X</Type>\n\t</Event>\n\t<Event Name=\"C\">\n\t\t<Type>Z</Type>\n\t</Event>\n"
            "\t<Row>r1, 5</Row>\n\t<Row>r2, 5</Row>\n\t<Row>r3, 5</Row>\n\t<Unit id=\"u\" side=\"red\"/>\n</Story>\n";
        std::string edited = story;
        const auto change = [&](const std::string& from, const std::string& to) {
            const auto at = edited.find(from);
            expect(at != std::string::npos, "the fixture has " + from);
            if (at != std::string::npos) edited.replace(at, from.size(), to);
        };
        change("<Param>1</Param>", "<Param>2</Param>\n\t\t<Reward>gold</Reward>");
        change("\t<Event Name=\"C\">", "\t<Event Name=\"B2\">\n\t\t<Type>Y</Type>\n\t</Event>\n\t<Event Name=\"B3\"><Type>Y</Type></Event>\n\t<Event Name=\"C\">");
        change("\t<Event Name=\"B\">\n\t\t<Type>X</Type>\n\t</Event>\n", "");
        change("r2, 5", "r2, 9");
        change("side=\"red\"", "side=\"blue\"");
        const auto made = drafted("Xml/Story.xml", story, edited);
        expect(made.draft.problem.empty() && made.draft.changes == 6 && squeezed(made.merged) == squeezed(edited),
            "events, rows and attributes: " + made.draft.problem + "\n" + made.draft.text + made.merged);
        expect(made.draft.text.find("[@Name='A']/Param\" old=\"1\" value=\"2\"") != std::string::npos
            && made.draft.text.find("/Row[.='r2, 5']\" old=\"r2, 5\" value=\"r2, 9\"") != std::string::npos
            && count(made.draft.text, "<add ") == 1, "neighbours go in together and rows are named by what they hold:\n" + made.draft.text);
    }
    {
        const auto twins = drafted("Xml/Twins.xml", "<A><L><V>1</V><V>1</V><W>x</W></L><L><V>3</V></L></A>", "<A><L><V>1</V><V>2</V><W>x</W></L><L><V>3</V></L></A>");
        expect(twins.draft.problem.empty() && squeezed(twins.merged) == "<A><L><V>1</V><V>2</V><W>x</W></L><L><V>3</V></L></A>",
            "one of two equal rows: the element around them is replaced: " + twins.draft.problem + twins.draft.text);
        const auto order = drafted("Xml/Order.xml", "<A><R>1</R><R>2</R><R>3</R><X>1</X><Y>2</Y></A>", "<A><Y>2</Y><X>1</X><R>3</R><R>1</R><R>2</R></A>");
        expect(order.draft.problem.empty() && squeezed(order.merged).find("<R>3</R><R>1</R><R>2</R>") != std::string::npos,
            "rows of one tag keep the edited order: " + order.draft.problem + order.draft.text);
        const auto filled = drafted("Xml/Filled.xml", "<A><E/><F>x</F></A>", "<A><E><G>1</G></E><F><G>2</G></F></A>");
        expect(filled.draft.problem.empty() && squeezed(filled.merged) == "<A><E><G>1</G></E><F><G>2</G></F></A>", "an empty and a plain element get children: " + filled.draft.problem);
        const auto same = drafted("Xml/Same.xml", constants, "<GameConstants><Old>1</Old><Range>2000</Range><Max_Build_Queue>5</Max_Build_Queue></GameConstants>");
        expect(same.draft.problem.find("says the same") != std::string::npos && same.draft.text.empty(), "layout, comments and the order of single tags are no change");
        const auto broken = drafted("Xml/Broken.xml", "<A>\n<B>1</B\n<C>2</C>\n</A>\n", "<A>\n<B>1</B>\n<C>2</C>\n</A>\n");
        expect(broken.draft.problem.empty() && broken.draft.text.find("<edit>") != std::string::npos && broken.merged == "<A>\n<B>1</B>\n<C>2</C>\n</A>\n",
            "a repaired file becomes a text change: " + broken.draft.problem + broken.merged);
    }
    {
        const std::string script = "require(\"Lib\")\r\nfunction A()\r\n  x = 1\r\n  y = 2\r\nend\r\n\r\nfunction B()\r\n  x = 1\r\n  y = 2\r\nend\r\n";
        const Files library{{"Scripts/Library/Lib.lua", "function Shared() end\n"}};
        const auto made = drafted("Scripts/A.lua", script,
            "require(\"Lib\")\nfunction A()\n    x = 1\n  if x < 3 and \"a\" then y = 2 end\nend\nfunction B()\n  x = 1\nend\n"
            "function Shared() return 1 end\nlocal c = 2\nfunction Fresh() return c end\n", library);
        expect(made.draft.problem.empty() && made.draft.changes == 3, "changed, removed and added code: " + made.draft.problem + "\n" + made.draft.text);
        expect(made.draft.text.find("<append replaces=\"Shared\" adds=\"Fresh\">") != std::string::npos && made.merged.find("then y = 2 end\r\nend\r\n") != std::string::npos
            && count(made.merged, "y = 2") == 1 && made.merged.find("function Shared() return 1 end\r\nlocal c = 2\r\n") != std::string::npos,
            "code at the end is appended and the line ends stay:\n" + made.draft.text + made.merged);
        const auto table = drafted("Scripts/T.lua", "t = { 1, 2 }\nreturn t\n", "t = { 1, 2 }\nreturn t\n-- end\n");
        expect(table.draft.problem.empty() && table.draft.text.find("<append") == std::string::npos, "a script that returns takes an edit: " + table.draft.problem);
        const auto plain = drafted("Resources/A.rc", "IDD_A DIALOG 0,0\n A 1\n B\n A 1\n B\nEND\n", "IDD_A DIALOG 0,0\n A 1\n B\n A 1\n C\nEND\n");
        expect(plain.draft.problem.empty() && squeezed(plain.merged) == "IDD_ADIALOG0,0A1BA1CEND", "other text: enough lines around it to stand once: " + plain.draft.problem);
    }
    { // two small edits beside elements of another tag
        const auto units = [](const std::string& added, const std::string& health) {
            return "<Units><SpaceUnit Name=\"A\"><H>100</H></SpaceUnit>" + added + "<Squadron Name=\"S1\"><N>3</N></Squadron>"
                "<SpaceUnit Name=\"B\"><H>" + health + "</H></SpaceUnit><Squadron Name=\"S2\"><N>4</N></Squadron></Units>";
        };
        const std::string fresh = "<SpaceUnit Name=\"C\"><H>150</H></SpaceUnit>";
        const auto made = drafted("Xml/Mixed.xml", units("", "200"), units(fresh, "250"));
        expect(made.draft.problem.empty() && made.draft.changes == 2, "a new unit and a new value: " + made.draft.problem + "\n" + made.draft.text);
        // The edited copy again: every element once, and each tag in the edited order.
        const auto merged = squeezed(made.merged);
        const auto a = merged.find("<SpaceUnitName=\"A\"><H>100</H></SpaceUnit>"), c = merged.find(squeezed(fresh)),
            b = merged.find("<SpaceUnitName=\"B\"><H>250</H></SpaceUnit>"), s1 = merged.find("<SquadronName=\"S1\"><N>3</N></Squadron>"),
            s2 = merged.find("<SquadronName=\"S2\"><N>4</N></Squadron>");
        expect(merged.size() == squeezed(units(fresh, "250")).size() && a < c && c < b && b != std::string::npos && s1 < s2 && s2 != std::string::npos,
            "merging it gives the edited copy back: " + made.merged);
    }
    { // the author of the mod may take over what a drafted patch inserts
        const std::string path = "Scripts/U.lua", without = "t = {\n  \"One\",\n  \"Two\",\n}\n", with = "t = {\n  \"One\",\n  \"New\",\n  \"Two\",\n}\n";
        const auto made = drafted(path, without, with);
        expect(made.draft.problem.empty() && made.merged == with, "a drafted insertion: " + made.draft.problem + made.merged);
        const Mods updated({{"submod", {{"EAWR/Patches/made.eawpatch", made.draft.text}}}, {"mod", {{path, with}}}});
        expect(updated.feature().state == vfs::PatchState::applied && updated.text(path) == with && updated.feature().notes.size() == 1,
            "an update of the mod that has it already: " + updated.feature().problem + updated.text(path));
        const auto again = drafted(path, with, "t = {\n  \"One\",\n  \"New\",\n  \"New\",\n  \"Two\",\n}\n");
        expect(again.draft.problem.empty() && squeezed(again.merged) == "t={\"One\",\"New\",\"New\",\"Two\",}", "the same line once more, on purpose: " + again.draft.problem);
    }
    {
        const Mods mods({{"strong", {{"Xml/A.xml", "<A><V>3</V></A>"}, {"Xml/New.xml", "<A/>"}, {"Xml/B.xml", "<A><V>3</V></A>"},
                                     {"EAWR/Patches/b.eawpatch", patch("Xml/B.xml", "<set sel=\"/A/V\" value=\"4\"/>")}, {"Xml/Wide.xml", "\xff\xfe<"}}},
            {"weak", {{"EAWR/Patches/a.eawpatch", patch("Xml/A.xml", "<set sel=\"/A/V\" value=\"2\"/>")}}},
            {"mod", {{"Xml/A.xml", "<A><V>1</V></A>"}, {"Xml/B.xml", "<A><V>1</V></A>"}, {"Xml/Wide.xml", "<A/>"}}}});
        const auto over = mods.files->draft_patch("data/xml/a.xml", "strong");
        expect(over.problem.empty() && over.text.find("old=\"2\" value=\"3\"") != std::string::npos && over.text.find("path=\"Xml/A.xml\"") != std::string::npos,
            "the patch stands on what the weaker submods made of the file: " + over.problem + over.text);
        const auto says = [&](const std::string& path, const std::string& layer, const std::string& why) {
            const auto draft = mods.files->draft_patch(path, layer);
            expect(draft.text.empty() && draft.problem.find(why) != std::string::npos, path + ": " + draft.problem);
        };
        says("data/xml/new.xml", "strong", "nothing to patch");
        says("data/xml/a.xml", "weak", "has no copy");
        says("data/xml/b.xml", "strong", "already patches this file in \"b\"");
        says("data/xml/wide.xml", "strong", "UTF-16");
        says("data/xml/a.xml", "gone", "not mounted");
        says("data/eawr/patches/b.eawpatch", "strong", "not a path of a game file");
        std::string many = "<A>", more = "<A>";
        for (int at = 0; at < 500; ++at) {
            many += "<V" + std::to_string(at) + ">1</V" + std::to_string(at) + ">";
            more += "<V" + std::to_string(at) + ">2</V" + std::to_string(at) + ">";
        }
        expect(drafted("Xml/Many.xml", many + "</A>", more + "</A>").draft.problem.find("ship the whole file") != std::string::npos, "a rewritten file stays a full copy");
    }
}

void patch_files() {
    const std::string path = "Xml/GameConstants.xml";
    const auto fails = [&](const std::string& name, const std::string& text, const std::string_view problem) {
        const Mods mods({{"submod", {{"EAWR/Patches/one.eawpatch", text}}}, {"mod", {{path, constants}}}});
        expect(mods.feature().state == vfs::PatchState::failed && mods.feature().problem.find(problem) != std::string::npos,
            name + ": \"" + mods.feature().problem + "\"");
    };
    fails("no XML", "hello", "no XML element");
    fails("another root", "<diff/>", "does not start with <patch>");
    fails("empty", "<patch/>", "changes nothing");
    fails("no such file", patch("Xml/None.xml", "<remove sel=\"/A/B\"/>"), "no mod below this submod has this file");
    fails("outside Data", patch("../x.xml", "<remove sel=\"/A/B\"/>"), "not a path of a game file");
    fails("its own folder", patch("EAWR/Patches/one.eawpatch", "<remove sel=\"/A/B\"/>"), "not a path of a game file");
    const Mods two({{"submod", {{"EAWR/Patches/one.eawpatch", patch("Xml/A.xml | Xml/B.xml", "<set sel=\"/A/V\" value=\"2\"/>")}}},
        {"mod", {{"Xml/A.xml", "<A><V>1</V></A>"}, {"Xml/B.xml", "<A><V>0</V></A>"}}}});
    expect(two.text("Xml/A.xml") == "<A><V>2</V></A>" && two.text("Xml/B.xml") == "<A><V>2</V></A>" && two.feature().files.size() == 2, "one change in two files");
}

} // namespace

int main() {
    values();
    who_changed_what();
    elements();
    scripts();
    insertions();
    limits();
    encodings();
    several_submods();
    every_reader();
    switched_off();
    patch_files();
    drafts();
    start_gate();
    if (checker.failures == 0) std::cout << "submod patches: all checks passed\n";
    return checker.finish();
}
