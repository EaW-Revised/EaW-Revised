#pragma once
#include "text_crawl.hpp"
#include "ui/bink_movie.hpp"

#include "eawr/data/ui/movie.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace godot { class Node; }

namespace eawr::presentation::godot_backend {

// FES-16, WST-73: plays movies over the whole window, one after the other: the startup movies and a story's START_MOVIE. Black
// under the picture, which keeps its own proportions; the movie's own sound at the master volume; the picture follows the
// sound. The layer lives as long as this object, so nothing shows between two movies. The caller owns the order, the keys and
// what happens after a movie.
class FullScreenMovie final {
public:
    // `kind` names the movies in the log ("startup": `EAWR startup movie ...`).
    FullScreenMovie(godot::Node& host, std::string kind, int layer);
    ~FullScreenMovie();
    FullScreenMovie(const FullScreenMovie&) = delete;
    FullScreenMovie& operator=(const FullScreenMovie&) = delete;
    // Starts the declared movie from its beginning, in place of the one that plays. False, with one line in the log, when its
    // file is missing or is no Bink 1 movie, or when neither `decoder` (empty when there is none) nor the converted movie cache
    // can play it. The text crawl the movie names is drawn over it with `texts`; one that cannot be drawn leaves the movie
    // without it, with one line in the log.
    [[nodiscard]] bool open(const vfs::Vfs& filesystem, const data::ui::MovieDefinition& movie, BinkSourceFactory decoder,
        const MovieTexts& texts);
    // Once per frame. False once the movie is over: it ran out, could not be decoded or showed no picture in time.
    [[nodiscard]] bool service(double delta);
    // Ends the movie and its sound; the black layer stays.
    void close();
    // Pictures shown of this movie, and whether a decoder plays it (else the silent converted cache does).
    [[nodiscard]] std::uint32_t frames() const;
    [[nodiscard]] bool decoding() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
