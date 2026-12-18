#pragma once

// Small Bink 1 (revision i) movies the tests write themselves: flat 8 x 8 blocks, an optional alpha plane and an optional
// sound track with a constant level. No game data.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bink_test {

struct Block { std::uint8_t luma{}, blue{}, red{}, alpha{}; };

struct Frame {
    Block left, right; // the colours of the picture's left and right half
    bool repeat{};     // every block is "as in the frame before"
    float sound{};     // the level of this frame's sound block
};

struct Movie {
    std::uint32_t width{32}, height{16}, rate_numerator{30}, rate_denominator{1};
    bool alpha{};
    std::uint32_t sound_rate{}, sound_channels{};
    std::vector<Frame> frames;
};

class Bits {
public:
    void put(const std::uint32_t value, const unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            if (used_ % 8 == 0) bytes.push_back(std::byte{});
            bytes.back() |= static_cast<std::byte>((i < 32 ? (value >> i) & 1U : 0U) << (used_ % 8));
            ++used_;
        }
    }
    void align() { while (used_ % 32 != 0) put(0, 1); }
    std::vector<std::byte> bytes;
private:
    std::size_t used_{};
};

inline unsigned bit_length(std::uint32_t value) {
    unsigned length = 0;
    for (; value != 0; value >>= 1U) ++length;
    return length;
}

// A plane of `columns` x `rows` blocks: each row lists its block types and its colours; the other seven lists are empty.
inline void write_plane(Bits& out, const std::uint32_t width, const std::uint32_t rows, const std::uint8_t left, const std::uint8_t right,
                        const bool repeat) {
    const std::uint32_t columns = (width + 7) / 8;
    const unsigned block_bits = bit_length(columns + 511), big_bits = bit_length(width / 16 + 511), colour_bits = bit_length(columns * 64 + 511);
    const unsigned pattern_bits = bit_length(columns * 8 + 511), run_bits = bit_length(columns * 48 + 511);
    constexpr std::uint32_t fill = 6, skip = 0;
    out.put(0, 4 * (1 + 1 + 17 + 1 + 1 + 1 + 1)); // every code table is the plain four-bit one
    for (std::uint32_t row = 0; row < rows; ++row) {
        const bool first = row == 0;
        out.put(columns, block_bits); out.put(1, 1); out.put(repeat ? skip : fill, 4);
        if (first) out.put(0, big_bits);
        if (!repeat) {
            out.put(columns, colour_bits); out.put(0, 1);
            for (std::uint32_t column = 0; column < columns; ++column) {
                const std::uint32_t colour = column < columns / 2 ? left : right;
                out.put(colour >> 4U, 4); out.put(colour & 15U, 4);
            }
        } else if (first) out.put(0, colour_bits);
        if (!first) continue;
        out.put(0, pattern_bits);
        for (int list = 0; list < 4; ++list) out.put(0, block_bits); // motion and block levels
        out.put(0, run_bits);
    }
    out.align();
}

inline std::vector<std::byte> write_picture(const Movie& movie, const Frame& frame) {
    Bits out;
    const std::uint32_t rows = (movie.height + 7) / 8, colour_rows = (movie.height + 15) / 16, colour_width = movie.width / 2;
    if (movie.alpha) {
        out.put(0, 32);
        write_plane(out, movie.width, rows, frame.left.alpha, frame.right.alpha, frame.repeat);
    }
    out.put(0, 32);
    write_plane(out, movie.width, rows, frame.left.luma, frame.right.luma, frame.repeat);
    write_plane(out, colour_width, colour_rows, frame.left.red, frame.right.red, frame.repeat);
    write_plane(out, colour_width, colour_rows, frame.left.blue, frame.right.blue, frame.repeat);
    return out.bytes;
}

// One sound block whose only part is the constant one.
inline std::vector<std::byte> write_sound(const Movie& movie, const float level) {
    Bits out;
    const unsigned length_bits = (movie.sound_rate < 22050 ? 9U : movie.sound_rate < 44100 ? 10U : 11U) + (movie.sound_channels == 2 ? 1U : 0U);
    const std::uint32_t length = 1U << length_bits;
    out.put((length - length / 16) * 2, 32); // decoded bytes
    const auto number = [&](const float value) { // value = digits * 2^(power - 23)
        constexpr std::uint32_t power = 20;
        out.put(power, 5);
        out.put(static_cast<std::uint32_t>(value * 8.0F), 23);
        out.put(0, 1);
    };
    number(level); number(0.0F);
    // The number of hearing bands below half the rate: 23 up to 12 kHz, 25 at the two usual rates.
    const int bands = movie.sound_rate <= 24000 ? 23 : 25;
    for (int band = 0; band < bands; ++band) out.put(0, 8);
    for (std::uint32_t at = 2; at < length;) { out.put(1, 1); out.put(15, 4); out.put(0, 4); at += 64 * 8; }
    out.align();
    return out.bytes;
}

inline std::vector<std::byte> write(const Movie& movie) {
    std::vector<std::byte> out;
    const auto word = [&](const std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((value >> (8U * i)) & 0xffU));
    };
    const auto set = [&](const std::size_t at, const std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) out[at + i] = static_cast<std::byte>((value >> (8U * i)) & 0xffU);
    };
    const auto count = static_cast<std::uint32_t>(movie.frames.size());
    const bool sound = movie.sound_channels != 0;
    word(0x694b4942U); word(0); word(count); word(0); word(count); // "BIKi"
    word(movie.width); word(movie.height); word(movie.rate_numerator); word(movie.rate_denominator);
    word(movie.alpha ? 0x00100000U : 0U); word(sound ? 1U : 0U);
    if (sound) {
        word(movie.sound_rate * movie.sound_channels * 2);
        word(movie.sound_rate | ((movie.sound_channels == 2 ? 0x6000U : 0x4000U) << 16U));
        word(0);
    }
    const std::size_t table = out.size();
    for (std::uint32_t i = 0; i <= count; ++i) word(0);
    std::uint32_t largest = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto start = static_cast<std::uint32_t>(out.size());
        set(table + 4ULL * i, start | (i == 0 ? 1U : 0U));
        if (sound) {
            const auto block = write_sound(movie, movie.frames[i].sound);
            word(static_cast<std::uint32_t>(block.size()));
            out.insert(out.end(), block.begin(), block.end());
        }
        const auto picture = write_picture(movie, movie.frames[i]);
        out.insert(out.end(), picture.begin(), picture.end());
        const auto size = static_cast<std::uint32_t>(out.size()) - start;
        if (size > largest) largest = size;
    }
    set(table + 4ULL * count, static_cast<std::uint32_t>(out.size()));
    set(4, static_cast<std::uint32_t>(out.size()) - 8);
    set(12, largest);
    return out;
}

} // namespace bink_test
