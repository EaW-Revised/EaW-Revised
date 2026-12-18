#pragma once
#include "ui/bink_movie.hpp"
#include <memory>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend {

// EAWR_MOVIE_DECODER, a developer switch: `library`, `helper` or `cache` uses only that way to play a movie. Unset or
// anything else tries all three in this order.
enum class MovieDecoderChoice { automatic, library, helper, cache };
[[nodiscard]] MovieDecoderChoice movie_decoder_choice(std::string_view value);
[[nodiscard]] MovieDecoderChoice movie_decoder_choice();

// The optional `eawr_movie` library (apps/movie_decoder), loaded from one folder and never searched for elsewhere.
// It is checked by its interface number, not by a checksum: a player may replace the FFmpeg libraries beside it.
class MovieLibrary final : public std::enable_shared_from_this<MovieLibrary> {
public:
    [[nodiscard]] static std::shared_ptr<const MovieLibrary> load(std::u8string_view folder, std::string& problem);
    // The library beside the viewer's own, loaded on the first call; null when it is absent or refused.
    [[nodiscard]] static std::shared_ptr<const MovieLibrary> installed();
    // Why installed() is null; empty when it is not.
    [[nodiscard]] static const std::string& installed_problem();
    // The decoder behind the library and its version, as it reports them.
    [[nodiscard]] const std::string& about() const { return about_; }
    [[nodiscard]] static const char* file_name();
    ~MovieLibrary();
    MovieLibrary(const MovieLibrary&) = delete;
    MovieLibrary& operator=(const MovieLibrary&) = delete;
    // Null when the movie is refused; `source` is taken only on success, so another decoder can try it. Call this, and
    // the decoder it returns, on the movie's own thread.
    [[nodiscard]] std::unique_ptr<BinkDecoder> open(std::vector<std::byte>& source, std::shared_ptr<std::atomic_bool> cancelled) const;
    struct Calls;
private:
    MovieLibrary();
    std::unique_ptr<Calls> calls_;
    std::string about_;
};

// HMV-03: one factory that asks the library first and `helper` (may be empty) second. Empty when the choice leaves neither,
// so the caller goes straight to the converted cache.
[[nodiscard]] BinkSourceFactory movie_decoder_factory(MovieDecoderChoice choice, std::shared_ptr<const MovieLibrary> library,
                                                      BinkSourceFactory helper);
// The log's line on the ways a movie can be played here, in their order.
[[nodiscard]] std::string movie_ways(MovieDecoderChoice choice, const MovieLibrary* library, const std::string& problem, bool helper);

} // namespace eawr::presentation::godot_backend
