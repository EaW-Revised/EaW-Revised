#pragma once

// HUD movies (G12, #237; docs/ui/hud-movies.md). A movie name (a story
// COMMANDBAR_MOVIE or MULTIMEDIA argument, a faction's intro movie) resolves
// through the effective data/xml/movies.xml, and its Movie_File resolves
// independently through the same VFS, so a mod can replace either. The file
// is identified by its signature, never by its extension. FoC ships Bink 1,
// which the player cannot decode; the player converts it once with their own
// FFmpeg (tools/ui/convert_hud_movie.py) into a local Theora cache that the
// presentation layer plays. Engine-free.

#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <array>
#include <span>
#include <string>
#include <string_view>

namespace eawr::data::ui {

namespace diagnostic_codes {
inline constexpr std::string_view movie_catalog = "EAWR-UI-0701";     // movies.xml missing or malformed
inline constexpr std::string_view movie_unknown = "EAWR-UI-0702";     // name not declared in movies.xml
inline constexpr std::string_view movie_file = "EAWR-UI-0703";        // Movie_File empty or not in the VFS
inline constexpr std::string_view movie_format = "EAWR-UI-0704";      // not Bink 1 (Bink 2 or unknown)
inline constexpr std::string_view movie_unconverted = "EAWR-UI-0705"; // no Theora cache entry for these bytes
inline constexpr std::string_view movie_converter = "EAWR-UI-0706";   // no usable FFmpeg for the conversion
inline constexpr std::string_view movie_conversion = "EAWR-UI-0707";  // conversion or cache write failed
inline constexpr std::string_view movie_undecodable = "EAWR-UI-0708"; // cache entry decodes no frame
} // namespace diagnostic_codes

inline constexpr std::string_view movies_xml_path = "data/xml/movies.xml";

// Bumped when the conversion recipe changes, so old cache entries are not used.
inline constexpr std::string_view movie_cache_recipe = "hud-v1";

enum class MovieFormat { bink1, bink2, ogg, unknown };

// From the first bytes: `BIK` Bink 1, `KB2` Bink 2, `OggS` Ogg.
[[nodiscard]] MovieFormat movie_format(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] std::string_view to_string(MovieFormat format) noexcept;

struct HudMovie {
    std::string name;          // as declared in movies.xml
    vfs::AssetRecord source;   // the Movie_File as the effective VFS supplies it
    MovieFormat format{MovieFormat::unknown};
    bool alpha{};              // <Alpha>: the portrait is composited over the HUD
    float offset_x{};          // <Commandbar_Offset>, reference units
    float offset_y{};
    // SHA-256 of the source bytes plus the recipe and the alpha packing, so
    // a mod that replaces the bytes selects another entry and identical files
    // under several names share one.
    std::string cache_key;
};

// The declaration a full-screen request reads (WGP-107..110), without opening
// the file: the authored Movie_File, whether a game-hiding playback may be
// skipped (`Cannot_Skip`), whether the credits roll over it (`Has_Credits`), and the
// text crawl drawn over it (`Text_Crawl_Name`, text_crawl.hpp) with its frames.
// Same lookup and errors as resolve_hud_movie up to movie_file (an empty
// Movie_File); the file itself is not checked here.
struct MovieDefinition {
    std::string name;
    std::string file;
    bool cannot_skip{};
    bool has_credits{};
    std::string text_crawl;            // empty: none
    std::int32_t text_crawl_start{};   // the movie frame the crawl starts with
    std::int32_t text_crawl_end{-1};   // the movie frame it stops after; negative: when it is over
};
[[nodiscard]] core::Result<MovieDefinition> resolve_movie_definition(const vfs::Vfs& filesystem, std::string_view name);
// Startup alone treats an empty Movie_File as an intentional slot.
[[nodiscard]] core::Result<MovieDefinition> resolve_startup_movie(const vfs::Vfs& filesystem, std::string_view name);

// The viewer launch argument `--eawr-skip-intros` (a bare flag; the launcher's "skip intro movies" option): the
// startup sequence plays no movie at all, neither the stock slots nor a mod's declared ones, and the main menu
// shows at once as if the player had skipped each. Loading screens, menu and in-game movies are not startup
// movies and are unaffected. Absent, the sequence is unchanged. It is not a settings key.
inline constexpr std::string_view skip_intros_argument = "--eawr-skip-intros";
[[nodiscard]] inline bool skip_intros_requested(std::span<const std::string> arguments) noexcept {
    for (const auto& argument : arguments) {
        if (argument == skip_intros_argument) return true;
    }
    return false;
}

// One launch owns one sequence; empty and failed slots advance just like completed clips.
enum class StartupMovieInput { escape, space, other_key, mouse };
class StartupMovieSequence {
public:
    StartupMovieSequence() = default;
    // With `skip_intros` the sequence starts finished: current() is empty and nothing skips or restarts it.
    explicit StartupMovieSequence(const bool skip_intros) noexcept : index_{skip_intros ? slots_.size() : 0} {}
    [[nodiscard]] std::string_view current() const noexcept {
        return index_ < slots_.size() ? slots_[index_] : std::string_view{};
    }
    void advance() noexcept { if (index_ < slots_.size()) ++index_; }
    void set_cannot_skip(bool value) noexcept { cannot_skip_ = value; }
    [[nodiscard]] bool skip(StartupMovieInput input) noexcept {
        if (cannot_skip_ || current().empty() || (input != StartupMovieInput::escape && input != StartupMovieInput::space)) return false;
        advance(); return true;
    }
private:
    static constexpr std::array<std::string_view, 3> slots_{"Logo1", "Logo2", "Logo3"};
    std::size_t index_{};
    bool cannot_skip_{};
};

// FES-16: a decoded startup movie that has shown no first picture after this long is skipped, so a decoder that neither
// delivers nor fails cannot hold the main menu behind the black movie layer.
inline constexpr double startup_movie_first_picture_seconds = 3.0;
// The most one frame counts towards that wait: a single long main-thread stall never skips a movie that works.
inline constexpr double startup_movie_wait_step_seconds = 0.5;
class StartupMovieWait {
public:
    void reset() noexcept { waited_ = 0.0; }
    // Once per frame of a decoded movie: `frame_seconds` since the previous frame, `shown` whether a picture of this
    // movie has been on screen. True when the movie is overdue.
    [[nodiscard]] bool overdue(const double frame_seconds, const bool shown) noexcept {
        if (shown) return false;
        waited_ += std::clamp(frame_seconds, 0.0, startup_movie_wait_step_seconds);
        return waited_ >= startup_movie_first_picture_seconds;
    }

private:
    double waited_{};
};

// Resolves `name` (ASCII case-insensitive; a later declaration of the same
// name wins) and identifies its file. Errors: movie_catalog, movie_unknown,
// movie_file, movie_format. Only Bink 1 resolves: it is all FoC and the
// surveyed mods ship, and the only format the conversion recipe covers.
[[nodiscard]] core::Result<HudMovie> resolve_hud_movie(const vfs::Vfs& filesystem, std::string_view name);

// The file name of the movie's converted Theora entry in the player's movie
// cache directory: `<cache_key>.ogv`.
[[nodiscard]] std::string movie_cache_file(const HudMovie& movie);

// SND-41/69: an authored association, never inferred from a sound event name.
struct SpeechMovieRequest { std::string speech, movie; };
struct SpeechMovie { std::string speech; HudMovie movie; };
[[nodiscard]] core::Result<SpeechMovie> resolve_speech_movie(const vfs::Vfs& filesystem,
    const SpeechMovieRequest& request);
struct CommandBarMovieStyle {
    float offset_x{}, offset_y{};
    std::array<float, 4> colour{1, 1, 1, 1};
};
// G12: global command-bar offset/tint, in addition to each movie's offset.
[[nodiscard]] CommandBarMovieStyle command_bar_movie_style(const vfs::Vfs& filesystem);

} // namespace eawr::data::ui
