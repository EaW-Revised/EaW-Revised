// HUD movie contracts (G12, #237; docs/ui/hud-movies.md). Synthetic movies.xml
// and movie files on a two-layer chain; with EAWR_EAW_GAME_ROOT (and
// EAWR_MOD_HUD_ROOTS) every declaration of each corpus is resolved as well.

#include "eawr/data/ui/movie.hpp"

#include "ui_test_support.hpp"

#include <array>
#include <cstddef>
#include <iostream>
#include <regex>
#include <string>
#include <vector>
#include <utility>

namespace {
using namespace eawr;
namespace ui = data::ui;

void expect(const bool condition, const std::string& message) {
    test::ui::expect(condition, message.c_str());
}

bool fails_with(const core::Result<ui::HudMovie>& result, const std::string_view code) {
    return !result && result.error().code == code;
}

void synthetic() {
    test::ui::TempTree tree("movie");
    test::ui::write_text(tree.root / "parent/xml/movies.xml", R"(<?xml version="1.0"?>
<Movies>
  <Movie Name="Portrait"><Movie_File>Data\Art\Movies\Binked\portrait.bik</Movie_File>
    <Alpha>true</Alpha><Commandbar_Offset>0 -235</Commandbar_Offset></Movie>
  <Movie Name="Plain"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File></Movie>
  <!-- <Movie Name="Commented"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File></Movie> -->
  <Movie Name="Later"><Movie_File>Data\Art\Movies\Binked\absent.bik</Movie_File></Movie>
  <Movie Name="later"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File></Movie>
  <Movie Name="Empty"><Movie_File></Movie_File></Movie>
  <Movie Name="Crawl"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File><Text_Crawl_Name> Opening </Text_Crawl_Name>
    <Text_Crawl_Start_Frame>250</Text_Crawl_Start_Frame><Text_Crawl_End_Frame>900</Text_Crawl_End_Frame></Movie>
  <Movie Name="Missing"><Movie_File>Data\Art\Movies\Binked\absent.bik</Movie_File></Movie>
  <Movie Name="Bink2"><Movie_File>Data\Art\Movies\Binked\two.bk2</Movie_File></Movie>
  <Movie Name="Theora"><Movie_File>Data\Art\Movies\Binked\named.bik</Movie_File></Movie>
  <Movie Name="Junk"><Movie_File>Data\Art\Movies\Binked\junk.bik</Movie_File></Movie>
  <Movie Name="Roll"><Movie_File>Data\Art\Movies\Binked\absent.bik</Movie_File><Has_Credits> true </Has_Credits></Movie>
  <Movie Name="Locked"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File><Cannot_Skip>Yes</Cannot_Skip>
    <Has_Credits>false</Has_Credits></Movie>
  <Movie Name="Short"><Movie_File>Data\Art\Movies\Binked\plain.bik</Movie_File><Cannot_Skip>Y</Cannot_Skip>
    <Has_Credits>on</Has_Credits></Movie>
</Movies>)");
    test::ui::write_text(tree.root / "parent/art/movies/binked/portrait.bik", "BIKi parent bytes");
    test::ui::write_text(tree.root / "leaf/art/movies/binked/portrait.bik", "BIKi leaf bytes");
    test::ui::write_text(tree.root / "parent/art/movies/binked/plain.bik", "BIKi plain bytes");
    test::ui::write_text(tree.root / "parent/art/movies/binked/two.bk2", "KB2j bytes");
    test::ui::write_text(tree.root / "parent/art/movies/binked/named.bik", "OggS bytes");
    test::ui::write_text(tree.root / "parent/art/movies/binked/junk.bik", "RIFF bytes");
    test::ui::write_text(tree.root / "parent/xml/gameconstants.xml",
        "<GameConstants><CB_Movie_Offset>7 -13</CB_Movie_Offset>"
        "<CB_Movie_Color>128 64 32 220</CB_Movie_Color></GameConstants>");
    const std::array mounts{vfs::MountSpec{"leaf", tree.root / "leaf", "data", {}},
                            vfs::MountSpec{"parent", tree.root / "parent", "data", {}}};
    auto chain = vfs::Vfs::mount(mounts);
    auto parent = vfs::Vfs::mount(std::span(mounts).subspan(1));
    expect(chain && parent, "the synthetic movie chain mounts");
    if (!chain || !parent) return;

    const auto portrait = ui::resolve_hud_movie(chain.value(), "pOrTrAiT");
    expect(static_cast<bool>(portrait), "a declared movie resolves, name ASCII case-insensitive");
    if (portrait) {
        const ui::HudMovie& movie = portrait.value();
        expect(movie.name == "pOrTrAiT", "the movie keeps the requested name");
        expect(movie.source.layer_id == "leaf", "the Movie_File resolves through the chain independently of movies.xml");
        expect(movie.source.canonical_path == "data/art/movies/binked/portrait.bik",
            "a backslashed Movie_File is a logical VFS path");
        expect(movie.format == ui::MovieFormat::bink1, "the BIK signature identifies Bink 1");
        expect(movie.alpha, "<Alpha>true</Alpha> is kept");
        expect(movie.offset_x == 0.0F && movie.offset_y == -235.0F, "<Commandbar_Offset> is kept");
        expect(std::regex_match(movie.cache_key, std::regex("[0-9a-f]{64}-hud-v1-alpha")),
            "the cache key is the source SHA-256, the recipe and the alpha packing");
        expect(ui::movie_cache_file(movie) == movie.cache_key + ".ogv", "the cache entry is <key>.ogv");
        const auto inherited = ui::resolve_hud_movie(parent.value(), "Portrait");
        expect(inherited && inherited.value().cache_key != movie.cache_key,
            "replaced movie bytes select another cache entry");
    }
    const auto plain = ui::resolve_hud_movie(chain.value(), "Plain");
    const auto paired = ui::resolve_speech_movie(chain.value(), {"RENAMED_EVENT", "pOrTrAiT"});
    expect(paired && paired.value().speech == "RENAMED_EVENT"
        && paired.value().movie.source.layer_id == "leaf", "an arbitrary authored event/movie pair follows the mod chain");
    const auto changed = ui::resolve_speech_movie(chain.value(), {"RENAMED_EVENT", "Plain"});
    expect(changed && paired && changed.value().movie.cache_key != paired.value().movie.cache_key,
        "the same event uses its supplied movie association, not an event-name portrait table");
    const auto absent_pair = ui::resolve_speech_movie(chain.value(), {"RENAMED_EVENT", "Missing"});
    expect(!absent_pair && absent_pair.error().code == ui::diagnostic_codes::movie_file,
        "a missing paired movie is a recoverable diagnostic independent of speech admission");
    const auto style = ui::command_bar_movie_style(chain.value());
    expect(style.offset_x == 7 && style.offset_y == -13 && style.colour[3] == 220.0F / 255.0F,
        "command-bar offset and tint are authored data");
    expect(plain && !plain.value().alpha && plain.value().cache_key.ends_with("-hud-v1-rgb"),
        "a movie without <Alpha> is converted without the alpha packing");
    const auto later = ui::resolve_hud_movie(chain.value(), "Later");
    expect(later && later.value().source.canonical_path == "data/art/movies/binked/plain.bik",
        "a later declaration of the same name wins");
    expect(plain && later && plain.value().cache_key == later.value().cache_key,
        "two names on one file share one cache entry");

    expect(fails_with(ui::resolve_hud_movie(chain.value(), "Commented"), ui::diagnostic_codes::movie_unknown),
        "a commented-out declaration is not a movie (EAWR-UI-0702)");
    expect(fails_with(ui::resolve_hud_movie(chain.value(), "Unknown"), ui::diagnostic_codes::movie_unknown),
        "an undeclared name is EAWR-UI-0702");
    expect(fails_with(ui::resolve_hud_movie(chain.value(), "Empty"), ui::diagnostic_codes::movie_file),
        "an empty Movie_File is EAWR-UI-0703");
    const auto missing = ui::resolve_hud_movie(chain.value(), "Missing");
    expect(fails_with(missing, ui::diagnostic_codes::movie_file) &&
               missing.error().logical_path == "data/art/movies/binked/absent.bik",
        "a Movie_File the VFS lacks is EAWR-UI-0703 at its logical path");
    for (const char* name : {"Bink2", "Theora", "Junk"}) {
        expect(fails_with(ui::resolve_hud_movie(chain.value(), name), ui::diagnostic_codes::movie_format),
            std::string(name) + ": a file that is not Bink 1 is EAWR-UI-0704, whatever its extension");
    }

    // WGP-107..110: the full-screen request's declaration, without opening the file.
    const auto roll = ui::resolve_movie_definition(chain.value(), "roll");
    expect(roll && roll.value().has_credits && !roll.value().cannot_skip
            && roll.value().file == R"(Data\Art\Movies\Binked\absent.bik)",
        "a padded Has_Credits reads true; the declaration does not need the file");
    const auto locked = ui::resolve_movie_definition(chain.value(), "Locked");
    expect(locked && locked.value().cannot_skip && !locked.value().has_credits, "Cannot_Skip Yes reads true");
    const auto brief = ui::resolve_movie_definition(chain.value(), "Short");
    expect(brief && brief.value().cannot_skip && !brief.value().has_credits, "ML-25: Y reads true, on reads false");
    const auto plain_definition = ui::resolve_movie_definition(chain.value(), "Plain");
    expect(plain_definition && !plain_definition.value().cannot_skip && !plain_definition.value().has_credits,
        "absent flags are false");
    // TCR-01: the text crawl a movie names, and its frames.
    expect(plain_definition && plain_definition.value().text_crawl.empty() && plain_definition.value().text_crawl_start == 0
            && plain_definition.value().text_crawl_end == -1, "a movie without a crawl names none");
    const auto crawl = ui::resolve_movie_definition(chain.value(), "Crawl");
    expect(crawl && crawl.value().text_crawl == "Opening" && crawl.value().text_crawl_start == 250
            && crawl.value().text_crawl_end == 900, "a movie names its text crawl, its start and its end frame");
    const auto undeclared = ui::resolve_movie_definition(chain.value(), "Unknown");
    expect(!undeclared && undeclared.error().code == ui::diagnostic_codes::movie_unknown, "an undeclared name is EAWR-UI-0702");
    const auto empty_definition = ui::resolve_movie_definition(chain.value(), "Empty");
    expect(!empty_definition && empty_definition.error().code == ui::diagnostic_codes::movie_file,
        "an empty Movie_File is EAWR-UI-0703");
    const auto startup_empty = ui::resolve_startup_movie(chain.value(), "Empty");
    expect(startup_empty && startup_empty.value().file.empty(), "startup accepts an intentionally empty slot");
    const auto startup_missing = ui::resolve_startup_movie(chain.value(), "Missing");
    expect(startup_missing && !chain.value().open(startup_missing.value().file), "startup distinguishes a missing asset");
    ui::StartupMovieSequence sequence;
    expect(sequence.current() == "Logo1", "startup begins with Logo1");
    sequence.advance(); // empty slot
    expect(sequence.current() == "Logo2", "empty slot advances in order");
    using Input = ui::StartupMovieInput;
    expect(!sequence.skip(Input::other_key) && !sequence.skip(Input::mouse) && sequence.current() == "Logo2",
        "other keys and mouse clicks do not skip");
    sequence.set_cannot_skip(true);
    expect(!sequence.skip(Input::escape) && !sequence.skip(Input::space) && !sequence.skip(Input::other_key)
        && !sequence.skip(Input::mouse) && sequence.current() == "Logo2", "Cannot_Skip blocks all inputs");
    sequence.set_cannot_skip(false);
    expect(sequence.skip(Input::escape) && sequence.current() == "Logo3", "Escape advances to Logo3");
    expect(sequence.skip(Input::space) && sequence.current().empty(), "Space advances past Logo3");
    sequence.advance(); // missing or completed
    sequence.advance();
    expect(sequence.current().empty() && !sequence.skip(Input::escape), "finished sequence never restarts");

    // --eawr-skip-intros: the sequence starts finished (no stock or mod slot plays); absent it is unchanged.
    const std::vector<std::string> with_flag{"--eawr-game-root", "game", "--eawr-skip-intros"};
    const std::vector<std::string> near_miss{"--eawr-skip-intros-later", "--eawr-skip-intro", "skip-intros"};
    expect(ui::skip_intros_requested(with_flag) && !ui::skip_intros_requested(near_miss)
        && !ui::skip_intros_requested({}), "only the exact bare flag skips the intros");
    ui::StartupMovieSequence skipped{ui::skip_intros_requested(with_flag)};
    expect(skipped.current().empty() && !skipped.skip(Input::escape) && !skipped.skip(Input::space),
        "with the flag no startup movie is current and nothing restarts it");
    ui::StartupMovieSequence played{ui::skip_intros_requested(near_miss)};
    expect(played.current() == "Logo1", "without the flag the sequence still starts with Logo1");

    // FES-16: a movie with no first picture is overdue after three seconds of frames; a shown one never is.
    ui::StartupMovieWait silent;
    int frames_until_overdue = 0;
    while (frames_until_overdue < 1000 && !silent.overdue(0.25, false)) ++frames_until_overdue;
    expect(frames_until_overdue == 11, "a movie without a picture is overdue in its third second");
    silent.reset();
    expect(!silent.overdue(20.0, false), "one long stall (the setup load) does not skip a movie");
    silent.reset();
    expect(!silent.overdue(2.9, true) && !silent.overdue(2.9, true), "a movie that has shown a picture is never overdue");

    test::ui::write_text(tree.root / "broken/xml/movies.xml", "<Movies><Movie Name=\"x\">");
    const std::array broken{vfs::MountSpec{"broken", tree.root / "broken", "data", {}}};
    auto malformed = vfs::Vfs::mount(broken);
    expect(malformed && fails_with(ui::resolve_hud_movie(malformed.value(), "x"), ui::diagnostic_codes::movie_catalog),
        "a malformed movies.xml is EAWR-UI-0701");
    const std::array empty{vfs::MountSpec{"empty", tree.root / "leaf", "data", {}}};
    auto absent = vfs::Vfs::mount(empty);
    expect(absent && fails_with(ui::resolve_hud_movie(absent.value(), "Portrait"), ui::diagnostic_codes::movie_catalog),
        "a missing movies.xml is EAWR-UI-0701");

    const std::array<std::byte, 2> short_bytes{std::byte{'B'}, std::byte{'I'}};
    expect(ui::movie_format({}) == ui::MovieFormat::unknown && ui::movie_format(short_bytes) == ui::MovieFormat::unknown,
        "too few bytes are no format");
}

// Every declaration of a corpus resolves to Bink 1 or names a file the VFS
// lacks (EAWR-UI-0703): nothing else, in particular no Bink 2, is shipped.
void corpus(const std::string& label, const vfs::Vfs& filesystem) {
    const auto xml = filesystem.open(ui::movies_xml_path);
    expect(static_cast<bool>(xml), label + ": the corpus has movies.xml");
    if (!xml) return;
    std::string text(reinterpret_cast<const char*>(xml.value().data()), xml.value().size());
    text = std::regex_replace(text, std::regex(R"(<!--[\s\S]*?-->)"), "");
    const std::regex declaration(R"rx(<Movie\s+Name\s*=\s*"([^"]+)")rx", std::regex::icase);
    std::size_t resolved{};
    std::size_t missing{};
    for (auto it = std::sregex_iterator(text.begin(), text.end(), declaration); it != std::sregex_iterator(); ++it) {
        const std::string name = (*it)[1].str();
        const auto movie = ui::resolve_hud_movie(filesystem, name);
        if (movie) ++resolved;
        else if (movie.error().code == ui::diagnostic_codes::movie_file) ++missing;
        else expect(false, label + ": " + name + " fails with " + movie.error().code);
    }
    expect(resolved > 10, label + ": the corpus resolves its HUD movies");
    std::cout << "movies corpus " << label << ": " << resolved << " Bink 1, " << missing << " without a file\n";
}

} // namespace

void movie_contracts() {
    synthetic();
    if (auto retail = test::ui::foc_corpus("movies")) {
        corpus("FoC", *retail);
        const auto soldier = ui::resolve_hud_movie(*retail, "Underworld_soldier_Loop");
        expect(soldier && soldier.value().alpha && soldier.value().source.layer_id == "expansion",
            "FoC: the Underworld tactical intro portrait is an alpha Bink 1 from corruption");
    }
    for (const auto& mod : test::ui::mod_corpora("movies")) corpus(mod.name, mod.filesystem);
}
