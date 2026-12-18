#ifndef EAWR_MOVIE_H
#define EAWR_MOVIE_H

/* The plain C interface of the movie decoder library (docs/ui/hud-movies.md). The viewer loads the library at run
 * time and calls only these functions, so it needs no header or import library of the decoder behind them.
 * A movie belongs to one thread at a time. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Raise on every change of a struct, a function or a rule below; the viewer refuses any other number. */
#define EAWR_MOVIE_INTERFACE 1u

#define EAWR_MOVIE_MAX_WIDTH 1920u
#define EAWR_MOVIE_MAX_HEIGHT 1088u

enum {
    EAWR_MOVIE_OK = 0,
    EAWR_MOVIE_END = 1,          /* every frame was delivered */
    EAWR_MOVIE_BAD_ARGUMENT = -1,
    EAWR_MOVIE_NO_MEMORY = -2,
    EAWR_MOVIE_NOT_A_MOVIE = -3, /* no Bink 1 movie, or a damaged header */
    EAWR_MOVIE_TOO_LARGE = -4,   /* outside the limits of this library */
    EAWR_MOVIE_DAMAGED = -5      /* a frame that does not decode; the movie cannot go on */
};

typedef struct eawr_movie eawr_movie;

/* The movie's bytes. `read` returns the bytes copied, 0 at the end, negative to stop the decoder. `seek` goes to an
 * absolute position and returns it, or a negative value. Both are called only inside open, next and rewind. */
typedef struct eawr_movie_source {
    void* user;
    int64_t size;
    int32_t (*read)(void* user, uint8_t* to, int32_t size);
    int64_t (*seek)(void* user, int64_t position);
} eawr_movie_source;

typedef struct eawr_movie_facts {
    uint32_t width, height, frames;
    uint32_t rate_numerator, rate_denominator; /* frames per second */
    uint32_t alpha;                            /* 1 when the fourth plane is present */
    uint32_t sound_rate, sound_channels;       /* the first sound track; 0 without one that plays */
} eawr_movie_facts;

/* One picture and the sound stored with it. The pointers stay valid until the next call for this movie.
 * Planes: luma and alpha at full size; the two colour planes at half size, rounded up, limited range. */
typedef struct eawr_movie_frame {
    const uint8_t* luma;
    const uint8_t* blue;
    const uint8_t* red;
    const uint8_t* alpha; /* null without alpha */
    int32_t luma_stride, blue_stride, red_stride, alpha_stride;
    uint32_t number;      /* 1 for the first frame */
    uint32_t sound_frames;
    const float* sound;   /* interleaved, sound_frames * sound_channels samples, nominally -1 to 1 */
} eawr_movie_frame;

#if defined(_WIN32)
#define EAWR_MOVIE_CALL __cdecl
#else
#define EAWR_MOVIE_CALL
#endif

typedef uint32_t (EAWR_MOVIE_CALL *eawr_movie_interface_fn)(void);
typedef const char* (EAWR_MOVIE_CALL *eawr_movie_about_fn)(void);
typedef int32_t (EAWR_MOVIE_CALL *eawr_movie_open_fn)(const eawr_movie_source*, eawr_movie**);
typedef int32_t (EAWR_MOVIE_CALL *eawr_movie_get_facts_fn)(const eawr_movie*, eawr_movie_facts*);
typedef int32_t (EAWR_MOVIE_CALL *eawr_movie_next_fn)(eawr_movie*, eawr_movie_frame*);
typedef int32_t (EAWR_MOVIE_CALL *eawr_movie_rewind_fn)(eawr_movie*);
typedef void (EAWR_MOVIE_CALL *eawr_movie_close_fn)(eawr_movie*);

#if defined(EAWR_MOVIE_IMPLEMENTATION)
#if defined(_WIN32)
#define EAWR_MOVIE_API __declspec(dllexport)
#else
#define EAWR_MOVIE_API __attribute__((visibility("default")))
#endif
EAWR_MOVIE_API uint32_t EAWR_MOVIE_CALL eawr_movie_interface(void);
/* The decoder's version, licence and build options, as it reports them itself. */
EAWR_MOVIE_API const char* EAWR_MOVIE_CALL eawr_movie_about(void);
EAWR_MOVIE_API int32_t EAWR_MOVIE_CALL eawr_movie_open(const eawr_movie_source* source, eawr_movie** movie);
EAWR_MOVIE_API int32_t EAWR_MOVIE_CALL eawr_movie_get_facts(const eawr_movie* movie, eawr_movie_facts* facts);
EAWR_MOVIE_API int32_t EAWR_MOVIE_CALL eawr_movie_next(eawr_movie* movie, eawr_movie_frame* frame);
/* Back to the first frame, as freshly opened. */
EAWR_MOVIE_API int32_t EAWR_MOVIE_CALL eawr_movie_rewind(eawr_movie* movie);
EAWR_MOVIE_API void EAWR_MOVIE_CALL eawr_movie_close(eawr_movie* movie);
#endif

#ifdef __cplusplus
}
#endif

#endif
