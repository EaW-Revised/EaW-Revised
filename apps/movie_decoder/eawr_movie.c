#define EAWR_MOVIE_IMPLEMENTATION
#include "eawr_movie.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* The largest single allocation; a whole admitted movie file fits. */
#define MAX_ALLOCATION ((size_t)256 * 1024 * 1024)
#define READ_BUFFER 65536
#define MIN_SOUND_RATE 8000
#define MAX_SOUND_RATE 192000
/* The first frame carries about a second of sound ahead; a damaged packet must not grow the buffer without end. */
#define MAX_SOUND_SECONDS 4

struct eawr_movie {
    eawr_movie_source source;
    int64_t position;
    AVFormatContext* file;
    AVCodecContext* picture;
    AVCodecContext* voice;
    int picture_stream, voice_stream;
    AVPacket* packet;
    AVFrame* image;
    AVFrame* samples;
    float* sound;
    size_t sound_capacity; /* in samples */
    uint32_t sound_frames;
    uint32_t number;
    int32_t broken;
    eawr_movie_facts facts;
};

static int32_t code_of(const int error) {
    if (error == AVERROR(ENOMEM)) return EAWR_MOVIE_NO_MEMORY;
    return EAWR_MOVIE_DAMAGED;
}

static int read_bytes(void* opaque, uint8_t* to, int size) {
    eawr_movie* movie = opaque;
    const int64_t left = movie->source.size - movie->position;
    int32_t count;
    if (left <= 0) return AVERROR_EOF;
    if (size > left) size = (int)left;
    count = movie->source.read(movie->source.user, to, size);
    if (count == 0) return AVERROR_EOF;
    if (count < 0 || count > size) return AVERROR(EIO);
    movie->position += count;
    return count;
}

static int64_t seek_bytes(void* opaque, int64_t offset, int whence) {
    eawr_movie* movie = opaque;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE) return movie->source.size;
    if (whence == SEEK_CUR) offset += movie->position;
    else if (whence == SEEK_END) offset += movie->source.size;
    else if (whence != SEEK_SET) return AVERROR(EINVAL);
    if (offset < 0 || offset > movie->source.size) return AVERROR(EINVAL);
    if (movie->source.seek(movie->source.user, offset) != offset) return AVERROR(EIO);
    movie->position = offset;
    return offset;
}

static int open_decoder(const AVStream* stream, AVCodecContext** context) {
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    int result;
    avcodec_free_context(context);
    if (!codec) return AVERROR_DECODER_NOT_FOUND;
    *context = avcodec_alloc_context3(codec);
    if (!*context) return AVERROR(ENOMEM);
    result = avcodec_parameters_to_context(*context, stream->codecpar);
    if (result >= 0) {
        (*context)->thread_count = 1;
        result = avcodec_open2(*context, codec, NULL);
    }
    if (result < 0) avcodec_free_context(context);
    return result;
}

uint32_t EAWR_MOVIE_CALL eawr_movie_interface(void) { return EAWR_MOVIE_INTERFACE; }

const char* EAWR_MOVIE_CALL eawr_movie_about(void) {
    static char text[4096];
    if (text[0] == '\0')
        (void)snprintf(text, sizeof(text), "FFmpeg %s\n%s\n%s", av_version_info(), avcodec_license(), avcodec_configuration());
    return text;
}

void EAWR_MOVIE_CALL eawr_movie_close(eawr_movie* movie) {
    AVIOContext* io;
    if (!movie) return;
    io = movie->file ? movie->file->pb : NULL;
    avcodec_free_context(&movie->picture);
    avcodec_free_context(&movie->voice);
    avformat_close_input(&movie->file);
    if (io) {
        av_freep(&io->buffer);
        avio_context_free(&io);
    }
    av_packet_free(&movie->packet);
    av_frame_free(&movie->image);
    av_frame_free(&movie->samples);
    av_freep(&movie->sound);
    av_free(movie);
}

/* On failure the caller closes the movie, which frees whatever was made. */
static int32_t open_file(eawr_movie* movie) {
    const AVInputFormat* format = av_find_input_format("bink");
    const AVStream* stream;
    AVIOContext* io;
    uint8_t* buffer;
    int result;
    unsigned int i;

    if (!format) return EAWR_MOVIE_NOT_A_MOVIE;
    movie->packet = av_packet_alloc();
    movie->image = av_frame_alloc();
    movie->samples = av_frame_alloc();
    buffer = av_malloc(READ_BUFFER);
    io = buffer ? avio_alloc_context(buffer, READ_BUFFER, 0, movie, read_bytes, NULL, seek_bytes) : NULL;
    if (!io) {
        av_free(buffer);
        return EAWR_MOVIE_NO_MEMORY;
    }
    movie->file = avformat_alloc_context();
    if (!movie->file || !movie->packet || !movie->image || !movie->samples) {
        av_freep(&io->buffer);
        avio_context_free(&io);
        return EAWR_MOVIE_NO_MEMORY;
    }
    movie->file->pb = io;
    result = avformat_open_input(&movie->file, NULL, format, NULL);
    if (result < 0) {
        /* The failed open freed the file but not the caller's reader. */
        av_freep(&io->buffer);
        avio_context_free(&io);
        return result == AVERROR(ENOMEM) ? EAWR_MOVIE_NO_MEMORY : EAWR_MOVIE_NOT_A_MOVIE;
    }

    for (i = 0; i < movie->file->nb_streams; ++i) {
        const enum AVMediaType type = movie->file->streams[i]->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_VIDEO && movie->picture_stream < 0) movie->picture_stream = (int)i;
        if (type == AVMEDIA_TYPE_AUDIO && movie->voice_stream < 0) movie->voice_stream = (int)i;
    }
    if (movie->picture_stream < 0) return EAWR_MOVIE_NOT_A_MOVIE;
    stream = movie->file->streams[movie->picture_stream];
    /* The reader was named, not guessed, so it has not looked at the file's mark. */
    if ((stream->codecpar->codec_tag & 0xffffffU) != MKTAG('B', 'I', 'K', 0)
        || stream->codecpar->codec_id != AV_CODEC_ID_BINKVIDEO || stream->codecpar->width <= 0 || stream->codecpar->height <= 0
        || stream->duration <= 0 || stream->duration > UINT32_MAX || stream->avg_frame_rate.num <= 0
        || stream->avg_frame_rate.den <= 0) return EAWR_MOVIE_NOT_A_MOVIE;
    if ((uint32_t)stream->codecpar->width > EAWR_MOVIE_MAX_WIDTH || (uint32_t)stream->codecpar->height > EAWR_MOVIE_MAX_HEIGHT)
        return EAWR_MOVIE_TOO_LARGE;
    result = open_decoder(stream, &movie->picture);
    if (result < 0) return result == AVERROR(ENOMEM) ? EAWR_MOVIE_NO_MEMORY : EAWR_MOVIE_NOT_A_MOVIE;

    movie->facts.width = (uint32_t)stream->codecpar->width;
    movie->facts.height = (uint32_t)stream->codecpar->height;
    movie->facts.frames = (uint32_t)stream->duration;
    movie->facts.rate_numerator = (uint32_t)stream->avg_frame_rate.num;
    movie->facts.rate_denominator = (uint32_t)stream->avg_frame_rate.den;
    movie->facts.alpha = movie->picture->pix_fmt == AV_PIX_FMT_YUVA420P ? 1U : 0U;

    if (movie->voice_stream >= 0) {
        const AVStream* voice = movie->file->streams[movie->voice_stream];
        const int channels = voice->codecpar->ch_layout.nb_channels;
        const int rate = voice->codecpar->sample_rate;
        /* A track that does not open leaves the picture without sound. */
        if (channels < 1 || channels > 2 || rate < MIN_SOUND_RATE || rate > MAX_SOUND_RATE
            || open_decoder(voice, &movie->voice) < 0) movie->voice_stream = -1;
        else {
            movie->facts.sound_rate = (uint32_t)rate;
            movie->facts.sound_channels = (uint32_t)channels;
        }
    }
    return EAWR_MOVIE_OK;
}

int32_t EAWR_MOVIE_CALL eawr_movie_open(const eawr_movie_source* source, eawr_movie** result) {
    eawr_movie* movie;
    int32_t code;
    if (result) *result = NULL;
    if (!source || !result || !source->read || !source->seek || source->size <= 0) return EAWR_MOVIE_BAD_ARGUMENT;
    av_log_set_level(AV_LOG_QUIET);
    av_max_alloc(MAX_ALLOCATION);
    movie = av_mallocz(sizeof(*movie));
    if (!movie) return EAWR_MOVIE_NO_MEMORY;
    movie->source = *source;
    movie->picture_stream = movie->voice_stream = -1;
    if (source->seek(source->user, 0) != 0) code = EAWR_MOVIE_NOT_A_MOVIE;
    else code = open_file(movie);
    if (code != EAWR_MOVIE_OK) {
        eawr_movie_close(movie);
        return code;
    }
    *result = movie;
    return EAWR_MOVIE_OK;
}

int32_t EAWR_MOVIE_CALL eawr_movie_get_facts(const eawr_movie* movie, eawr_movie_facts* facts) {
    if (!movie || !facts) return EAWR_MOVIE_BAD_ARGUMENT;
    *facts = movie->facts;
    return EAWR_MOVIE_OK;
}

static int32_t add_sound(eawr_movie* movie) {
    const uint32_t channels = movie->facts.sound_channels;
    int result = avcodec_send_packet(movie->voice, movie->packet);
    if (result < 0) return code_of(result);
    while ((result = avcodec_receive_frame(movie->voice, movie->samples)) >= 0) {
        const AVFrame* samples = movie->samples;
        const size_t count = samples->nb_samples > 0 ? (size_t)samples->nb_samples : 0;
        const size_t have = (size_t)movie->sound_frames * channels, need = have + count * channels;
        float* to;
        size_t i;
        if ((uint32_t)samples->ch_layout.nb_channels != channels) return EAWR_MOVIE_DAMAGED;
        if (movie->sound_frames + count > (size_t)movie->facts.sound_rate * MAX_SOUND_SECONDS) return EAWR_MOVIE_TOO_LARGE;
        if (need > movie->sound_capacity) {
            float* grown = av_realloc_array(movie->sound, need * 2, sizeof(float));
            if (!grown) return EAWR_MOVIE_NO_MEMORY;
            movie->sound = grown;
            movie->sound_capacity = need * 2;
        }
        to = movie->sound + have;
        if (samples->format == AV_SAMPLE_FMT_FLT) memcpy(to, samples->data[0], count * channels * sizeof(float));
        else if (samples->format == AV_SAMPLE_FMT_FLTP) {
            uint32_t channel;
            for (channel = 0; channel < channels; ++channel) {
                const float* from = (const float*)samples->extended_data[channel];
                for (i = 0; i < count; ++i) to[i * channels + channel] = from[i];
            }
        } else return EAWR_MOVIE_DAMAGED;
        movie->sound_frames += (uint32_t)count;
        av_frame_unref(movie->samples);
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? EAWR_MOVIE_OK : code_of(result);
}

static int32_t decode_picture(eawr_movie* movie) {
    const AVFrame* image = movie->image;
    int result;
    /* An empty packet would mean "no more packets" to the decoder. */
    if (movie->packet->size <= 0) return EAWR_MOVIE_DAMAGED;
    result = avcodec_send_packet(movie->picture, movie->packet);
    if (result < 0) return code_of(result);
    av_frame_unref(movie->image);
    result = avcodec_receive_frame(movie->picture, movie->image);
    if (result < 0) return code_of(result);
    if (image->format != (movie->facts.alpha ? AV_PIX_FMT_YUVA420P : AV_PIX_FMT_YUV420P)
        || (uint32_t)image->width != movie->facts.width || (uint32_t)image->height != movie->facts.height
        || !image->data[0] || !image->data[1] || !image->data[2] || (movie->facts.alpha && !image->data[3]))
        return EAWR_MOVIE_DAMAGED;
    return EAWR_MOVIE_OK;
}

static int32_t next_frame(eawr_movie* movie) {
    movie->sound_frames = 0;
    if (movie->number >= movie->facts.frames) return EAWR_MOVIE_END;
    for (;;) {
        int32_t code = EAWR_MOVIE_OK;
        int stream;
        const int result = av_read_frame(movie->file, movie->packet);
        if (result < 0) return code_of(result);
        stream = movie->packet->stream_index;
        if (stream == movie->picture_stream) code = decode_picture(movie);
        else if (stream == movie->voice_stream) code = add_sound(movie);
        av_packet_unref(movie->packet);
        if (code != EAWR_MOVIE_OK) return code;
        if (stream == movie->picture_stream) {
            ++movie->number;
            return EAWR_MOVIE_OK;
        }
    }
}

int32_t EAWR_MOVIE_CALL eawr_movie_next(eawr_movie* movie, eawr_movie_frame* frame) {
    int32_t code;
    if (!movie || !frame) return EAWR_MOVIE_BAD_ARGUMENT;
    memset(frame, 0, sizeof(*frame));
    if (movie->broken != EAWR_MOVIE_OK) return movie->broken;
    code = next_frame(movie);
    if (code < 0) movie->broken = code;
    if (code != EAWR_MOVIE_OK) return code;
    frame->luma = movie->image->data[0];
    frame->blue = movie->image->data[1];
    frame->red = movie->image->data[2];
    frame->luma_stride = movie->image->linesize[0];
    frame->blue_stride = movie->image->linesize[1];
    frame->red_stride = movie->image->linesize[2];
    if (movie->facts.alpha) {
        frame->alpha = movie->image->data[3];
        frame->alpha_stride = movie->image->linesize[3];
    }
    frame->number = movie->number;
    frame->sound_frames = movie->sound_frames;
    frame->sound = movie->sound_frames ? movie->sound : NULL;
    return EAWR_MOVIE_OK;
}

int32_t EAWR_MOVIE_CALL eawr_movie_rewind(eawr_movie* movie) {
    int result;
    if (!movie) return EAWR_MOVIE_BAD_ARGUMENT;
    movie->number = movie->sound_frames = 0;
    movie->broken = EAWR_MOVIE_OK;
    av_frame_unref(movie->image);
    result = av_seek_frame(movie->file, movie->picture_stream, 0, AVSEEK_FLAG_BACKWARD);
    /* New decoders: the old ones would blend the end of the movie into its start. */
    if (result >= 0) result = open_decoder(movie->file->streams[movie->picture_stream], &movie->picture);
    if (result >= 0 && movie->voice_stream >= 0) result = open_decoder(movie->file->streams[movie->voice_stream], &movie->voice);
    if (result < 0) movie->broken = code_of(result);
    return movie->broken;
}
