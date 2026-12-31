#include "galactic_mode_internal.hpp"
#include "../bink_child.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/data/ui/movie.hpp"
#include "eawr/data/ui/text_database.hpp"

#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

// WST-73, #11277: the story's full-screen movies (START_MOVIE). The live session hands them over one at a time, in the story's
// order. The galaxy stands still behind the first of a chain and runs on behind the ones that follow another movie's end; what the
// story asked for after a movie shows after it. The end reported here is the moment the story goes on (StoryMovieDone).
namespace eawr::presentation::godot_backend {
namespace {
// Over everything the galaxy, a battle or a loading screen draws, under the console.
constexpr int story_movie_layer = 1000;
} // namespace

bool GalacticMode::State::open_story_movie(const std::string& name) {
    if (!filesystem || !host) return false;
    const auto movie = data::ui::resolve_movie_definition(*filesystem, name);
    if (!movie) {
        UtilityFunctions::printerr("EAWR story movie: ", String::utf8(core::format_diagnostic(movie.error()).c_str()));
        return false;
    }
    if (!full_movie) full_movie = std::make_unique<FullScreenMovie>(*host, "story", story_movie_layer);
    // The texts are read for a movie with a text crawl alone, and only while it opens.
    std::optional<data::ui::TextDatabase> database;
    std::optional<data::ui::TextLookup> lookup;
    if (!movie.value().text_crawl.empty())
        if (auto loaded = data::ui::load_language_text_database(*filesystem, "english")) lookup.emplace(database.emplace(std::move(loaded).value()));
    if (!full_movie->open(*filesystem, movie.value(), hud_bink_factory(options.game_root),
            {hud_fonts.get(), "english", lookup ? &*lookup : nullptr})) return false;
    full_movie_cannot_skip = movie.value().cannot_skip;
    // WST-48: a movie that starts stops the music.
    if (audio && !tactical) { audio->stop_music(); full_movie_stopped_music = true; }
    return true;
}

void GalacticMode::State::service_full_movie(const double delta) {
    if (!game) return;
    if (full_movie_cursor && !full_movie->service(delta)) finish_story_movie();
    const bool settling = game->story_movie_settling(); // before the query below: a movie that follows is there once this is false
    while (!full_movie_cursor) {
        const auto next = game->story_movie();
        if (!next) break;
        // A movie that is not in the movie table, names no file or cannot be opened is over at once.
        if (open_story_movie(next->name)) full_movie_cursor = next->cursor;
        else game->story_movie_finished(next->cursor);
    }
    if (!full_movie_cursor && !settling && !game->story_movie_settling()) close_full_movie();
}

void GalacticMode::State::finish_story_movie() {
    full_movie->close();
    game->story_movie_finished(std::exchange(full_movie_cursor, 0));
}

// WGP-109: Escape and Space end a movie that may be skipped; no other key does anything, and none reaches the game.
void GalacticMode::State::story_movie_key(const InputEventKey& key) {
    if (!key.is_pressed() || key.is_echo() || full_movie_cannot_skip) return;
    if (key.get_keycode() == KEY_ESCAPE || key.get_keycode() == KEY_SPACE) finish_story_movie();
}

// The last movie is over, or another game takes this one's place.
void GalacticMode::State::close_full_movie() {
    full_movie.reset();
    full_movie_cursor = 0;
    if (!full_movie_stopped_music) return;
    full_movie_stopped_music = false;
    if (!audio) return;

    // As in service_battle_dialog, a hidden prompt can still have a fight or a summary behind it.
    const auto frame = battle_dialog_frame();
    const auto action = audio::movie_music_return({
        .prompt = (battle_dialog && battle_dialog->visible()) || frame.pending_conflict || frame.conflict || frame.summary_hold != 0,
        .loading = loading != nullptr,
        .mounted = tactical != nullptr,
        .prompt_music = audio->prompt_music(),
    });
    // service_full_movie calls us again while settled. Once battle audio takes over it handles its own return.
    if (action == audio::MovieMusicReturn::wait) full_movie_stopped_music = true;
    if (action == audio::MovieMusicReturn::resume) audio->ambient(true);
}

bool GalacticMode::story_movie_playing() const { return state_->full_movie_cursor != 0; }

} // namespace eawr::presentation::godot_backend
