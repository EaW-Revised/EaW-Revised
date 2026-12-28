// The 3D text crawl of a full-screen movie (docs/behaviour/text-crawl.md): its data, its clock, its fades and its lines.

#include "eawr/data/ui/text_crawl.hpp"
#include "eawr/presentation/ui/text_crawl.hpp"
#include "eawr/vfs/vfs.hpp"

#include "ui_test_support.hpp"

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace data_ui = data::ui;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }
bool close_to(const float value, const double wanted) { return std::abs(static_cast<double>(value) - wanted) < 1e-5; }

void lookup() {
    test::ui::TempTree tree("text-crawl");
    const auto mount = [&](const std::string& layer) {
        const std::vector<vfs::MountSpec> mounts{vfs::MountSpec{layer, tree.root / layer, "data", {}}};
        return vfs::Vfs::mount(mounts);
    };
    test::ui::write_text(tree.root / "crawls/xml/starwars3dtextcrawl.xml", R"(<?xml version="1.0"?>
<StarWars3DTextScroll>
  <TextScroll name="OPENING">
    <Data_Specifications language="English">
      <Model_Name>Scroll.alo</Model_Name><Model_Camera_Bone_Name>eye</Model_Camera_Bone_Name>
      <Fadein_Start_Frame>5</Fadein_Start_Frame><Fadein_End_Frame>60</Fadein_End_Frame>
      <Fadeout_Start_Frame>1000</Fadeout_Start_Frame>
      <Has_Header>No</Has_Header><Header_Font_Size>64</Header_Font_Size><Header_Text_IDs>TITLE</Header_Text_IDs>
      <Font_Stretch_Factor>0.7</Font_Stretch_Factor><Font_Size>52</Font_Size>
      <Text_IDs>PART_1, PART_2,PART_3</Text_IDs>
      <Texture_Width_Pow_2>1024</Texture_Width_Pow_2><Texture_Height_Pow_2>2048</Texture_Height_Pow_2>
    </Data_Specifications>
    <Data_Specifications language="German"><Font_Size>60</Font_Size><Text_IDs></Text_IDs></Data_Specifications>
  </TextScroll>
  <TextScroll name="Opening"><Data_Specifications language="English"><Font_Size>1</Font_Size></Data_Specifications></TextScroll>
  <TextScroll name="Bare"><Data_Specifications language="English"/></TextScroll>
  <TextScroll name="Hollow"/>
</StarWars3DTextScroll>)");
    const auto files = mount("crawls");
    expect(static_cast<bool>(files), "the crawl fixture mounts");
    if (!files) return;
    const auto english = data_ui::resolve_text_crawl(files.value(), "Opening", "english");
    expect(static_cast<bool>(english), "a crawl is found whatever the case of its name");
    if (english) {
        const auto& crawl = english.value();
        expect(crawl.model == "Scroll.alo" && crawl.camera_bone == "eye" && crawl.shader == "MeshAlpha", "the authored values and the default shader");
        expect(crawl.fade_in_start == 5 && crawl.fade_in_end == 60 && crawl.fade_out_start == 1000 && crawl.fade_out_end == 0, "the fades");
        expect(!crawl.has_header && crawl.header.size == 64 && crawl.header.ids == std::vector<std::string>{"TITLE"}, "the header's own values");
        expect(crawl.text.size == 52 && close_to(crawl.text.stretch, 0.7) && crawl.text.ids == std::vector<std::string>{"PART_1", "PART_2", "PART_3"},
            "the first declaration of a name wins");
        expect(crawl.text.texture_width == 1024 && crawl.text.texture_height == 2048, "the texture size");
    }
    const auto german = data_ui::resolve_text_crawl(files.value(), "OPENING", "GERMAN");
    expect(german && german.value().text.size == 60 && german.value().text.ids.size() == 3 && german.value().model == "Scroll.alo",
        "a language changes only what it writes");
    const auto french = data_ui::resolve_text_crawl(files.value(), "OPENING", "french");
    expect(french && french.value().text.size == 52, "a language without a block uses the English one");
    const auto bare = data_ui::resolve_text_crawl(files.value(), "Bare", "english");
    expect(bare && bare.value().model == "W_TextScroll.alo" && bare.value().has_header && bare.value().text.size == 100
            && bare.value().text.font == "Arial Bold" && bare.value().text.texture_width == 512 && bare.value().text.texture_height == 128,
        "the original's defaults");
    for (const char* name : {"Hollow", "Absent"}) {
        const auto refused = data_ui::resolve_text_crawl(files.value(), name, "english");
        expect(!refused && refused.error().code == data_ui::diagnostic_codes::text_crawl_unknown, std::string(name) + " is no crawl");
    }
    std::filesystem::create_directories(tree.root / "empty");
    const auto none = mount("empty");
    const auto missing = none ? data_ui::resolve_text_crawl(none.value(), "Opening", "english")
                              : core::Result<data_ui::TextCrawlDefinition>::failure(none.error());
    expect(!missing && missing.error().code == data_ui::diagnostic_codes::text_crawl_catalog, "no crawl table is its own error");
}

void timing() {
    data_ui::MovieDefinition movie;
    movie.text_crawl_start = 250;
    expect(!ui::text_crawl_frame(movie, 0, 2000) && !ui::text_crawl_frame(movie, 248, 2000), "nothing before the start frame");
    expect(ui::text_crawl_frame(movie, 249, 2000) == 0 && ui::text_crawl_frame(movie, 349, 2000) == 100,
        "the crawl runs with the movie's frames from its start frame");
    expect(ui::text_crawl_frame(movie, 2248, 2000) == 1999 && !ui::text_crawl_frame(movie, 2249, 2000), "it is over with its animation");
    movie.text_crawl_end = 300;
    expect(ui::text_crawl_frame(movie, 299, 2000) == 50 && !ui::text_crawl_frame(movie, 300, 2000), "or after the movie's end frame");
}

void fades() {
    data_ui::TextCrawlDefinition crawl;
    crawl.fade_in_end = 80; crawl.fade_out_start = 210;
    const auto at = [&](const int frame) { return ui::text_crawl_opacity(crawl, frame, 236); };
    expect(close_to(at(0), 0) && close_to(at(40), 0.5) && close_to(at(80), 1) && close_to(at(81), 1) && close_to(at(209), 1), "the text fades in, then stands");
    expect(close_to(at(210), 25.0 / 26.0) && close_to(at(222), 0.5) && close_to(at(235), 0), "without an end frame it fades out until the animation ends");
    crawl.fade_out_end = 220;
    expect(close_to(at(214), 0.5) && close_to(at(219), 0) && close_to(at(230), 0), "an end frame ends the fade earlier");
    crawl.fade_in_start = crawl.fade_in_end = 0; crawl.fade_out_start = 236;
    expect(close_to(at(0), 1) && close_to(at(235), 1), "equal frames fade nothing");
}

void lines() {
    struct Ten final : ui::CharacterWidths {
        std::int32_t width(char16_t) override { return 10; }
    } ten;
    data_ui::TextCrawlText style;
    style.texture_width = 100; // nine characters fit
    using Lines = std::vector<ui::TextCrawlLine>;
    expect(ui::text_crawl_lines({u"aaa bbb ccc"}, style, false, ten) == Lines{{u"aaa bbb"}, {u"ccc"}, {u" "}, {u" "}},
        "a line breaks at the last space that fits, and two blank lines follow the paragraph");
    expect(ui::text_crawl_lines({u"a", u"b"}, style, false, ten) == Lines{{u"a"}, {u" "}, {u" "}, {u"b"}, {u" "}, {u" "}}, "paragraphs in order");
    expect(ui::text_crawl_lines({u"a\\nb\nc\n\nd"}, style, false, ten) == Lines{{u"a"}, {u"b"}, {u"c"}, {u"d"}, {u" "}, {u" "}},
        "both spellings of a line feed break; an empty line takes no room");
    expect(ui::text_crawl_lines({u"abcdefghijkl m"}, style, false, ten) == Lines{{u"abcdefghi"}, {u"jkl m"}, {u" "}, {u" "}},
        "a word wider than the texture breaks between letters");
    // Justified: 70 of 100 pixels with one space; a line that ends a sentence stays.
    expect(ui::text_crawl_lines({u"aaa bbb ccc."}, style, true, ten) == Lines{{u"aaa bbb", 30}, {u"ccc."}, {u" "}, {u" "}}, "justified lines fill the width");
    expect(ui::text_crawl_lines({u"aa bb cc dddd"}, style, true, ten).front() == ui::TextCrawlLine{u"aa bb cc", 10}, "the room is shared by the spaces");
    expect(ui::text_crawl_lines({u"word"}, style, true, ten).front() == ui::TextCrawlLine{u"word"}, "a line without a space cannot stretch");
    style.padding = 2;
    expect(ui::text_crawl_width({u"a b", 5}, 2, ten) == 41, "characters, padding and the added space");
    expect(ui::text_crawl_lines({u"aaaa bbbb"}, style, false, ten).size() == 4, "padding counts for the break");
    expect(ui::text_crawl_pitch(36) == 64 && ui::text_crawl_pitch(52) == 64 && ui::text_crawl_pitch(64) == 128 && ui::text_crawl_pitch(0) == 1,
        "lines stand on the next larger power of two");
}

} // namespace

void text_crawl_contracts() {
    lookup();
    timing();
    fades();
    lines();
}
