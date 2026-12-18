// A stand-in for the movie decoder library: same interface, no decoder. The movie's last byte picks the case.
#define EAWR_MOVIE_IMPLEMENTATION
#include "../../apps/movie_decoder/eawr_movie.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

struct eawr_movie {
    eawr_movie_facts facts{};
    unsigned mode{};
    std::uint32_t number{};
    std::vector<std::uint8_t> luma, colour, alpha;
    std::array<float, 8> sound{};
};

uint32_t eawr_movie_interface(void) {
#ifdef EAWR_FAKE_OTHER_INTERFACE
    return EAWR_MOVIE_INTERFACE + 1;
#else
    return EAWR_MOVIE_INTERFACE;
#endif
}
const char* eawr_movie_about(void) { return "fake"; }
int32_t eawr_movie_open(const eawr_movie_source* source, eawr_movie** result) {
    *result = nullptr;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(source->size));
    if (source->seek(source->user, 0) != 0 || source->seek(source->user, source->size + 1) >= 0
        || source->read(source->user, bytes.data(), static_cast<std::int32_t>(source->size)) != source->size
        || source->read(source->user, bytes.data(), 1) != 0) return EAWR_MOVIE_NOT_A_MOVIE;
    const auto word = [&](const std::size_t at) {
        return static_cast<std::uint32_t>(bytes[at] | (bytes[at + 1] << 8U) | (bytes[at + 2] << 16U)) | (static_cast<std::uint32_t>(bytes[at + 3]) << 24U);
    };
    const unsigned mode = bytes.back();
    if (mode == 1) return EAWR_MOVIE_DAMAGED;
    auto* movie = new (std::nothrow) eawr_movie;
    if (movie == nullptr) return EAWR_MOVIE_NO_MEMORY;
    movie->mode = mode;
    movie->facts = {word(20) + (mode == 2 ? 1U : 0U), word(24), word(8), word(28), word(32), (word(36) & 0x00100000U) != 0 ? 1U : 0U, 0, 0};
    if (word(40) != 0 && mode != 3) { movie->facts.sound_rate = word(48) & 0xffffU; movie->facts.sound_channels = 2; }
    const std::size_t pixels = static_cast<std::size_t>(movie->facts.width) * movie->facts.height;
    movie->luma.resize(pixels); movie->colour.assign(pixels, 128); movie->alpha.assign(pixels, 77);
    movie->sound = {-2.0F, 2.0F, 0.5F, -0.5F, 0.0F, 0.0F, 0.0F, 0.0F};
    *result = movie;
    return EAWR_MOVIE_OK;
}
int32_t eawr_movie_get_facts(const eawr_movie* movie, eawr_movie_facts* facts) { *facts = movie->facts; return EAWR_MOVIE_OK; }
int32_t eawr_movie_next(eawr_movie* movie, eawr_movie_frame* frame) {
    *frame = {};
    if (movie->number == movie->facts.frames) return EAWR_MOVIE_END;
    if (movie->mode == 4 && movie->number == 1) return EAWR_MOVIE_DAMAGED;
    ++movie->number;
    std::memset(movie->luma.data(), static_cast<int>(16 + movie->number), movie->luma.size());
    const auto width = static_cast<std::int32_t>(movie->facts.width);
    frame->luma = movie->luma.data(); frame->blue = frame->red = movie->colour.data();
    frame->luma_stride = movie->mode == 5 ? width - 1 : width;
    frame->blue_stride = frame->red_stride = width;
    if (movie->facts.alpha != 0) { frame->alpha = movie->alpha.data(); frame->alpha_stride = width; }
    frame->number = movie->mode == 6 ? movie->facts.frames + 1 : movie->number;
    if (movie->facts.sound_channels != 0 && movie->number == 1) { frame->sound_frames = 2; frame->sound = movie->sound.data(); }
    if (movie->mode == 7) { frame->sound_frames = 2; frame->sound = nullptr; }
    return EAWR_MOVIE_OK;
}
int32_t eawr_movie_rewind(eawr_movie* movie) {
    movie->number = 0;
    return movie->mode == 8 ? EAWR_MOVIE_DAMAGED : EAWR_MOVIE_OK;
}
#ifndef EAWR_FAKE_INCOMPLETE
void eawr_movie_close(eawr_movie* movie) { delete movie; }
#endif
