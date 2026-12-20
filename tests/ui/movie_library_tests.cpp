// HMV-01 to HMV-03: the movie decoder library behind the viewer's decoder interface.
//   movie_library_tests --contracts FAKE OTHER_INTERFACE INCOMPLETE SCRATCH   no decoder needed
//   movie_library_tests --package DEFAULT_FOLDER     the real library, on movies this test writes (77 without it)
//   movie_library_tests --game-data DEFAULT_FOLDER   the real library, on the player's own movies (77 without them)
#include "../../apps/movie_decoder/eawr_movie.h"
#include "../../apps/viewer/src/movie_library.hpp"
#include "ui/movie_convert.hpp"
#include "bink_test_movie.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <string>

using namespace eawr::presentation::godot_backend;
namespace fs = std::filesystem;

namespace {
int failures = 0;
void check(const bool good, const std::string& what) {
    if (good) return;
    ++failures;
    std::cerr << "FAILED: " << what << '\n';
}
std::string environment(const char* name) {
#ifdef _WIN32
    char* value{};
    std::size_t size{};
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
#endif
}
std::shared_ptr<std::atomic_bool> running() { return std::make_shared<std::atomic_bool>(false); }

// ---- pure functions

double wanted(const double light, const double blue, const double red, const int channel) {
    const double value = channel == 0 ? light + 1.402 * 255.0 / 224.0 * red
        : channel == 1 ? light - 0.344136 * 255.0 / 224.0 * blue - 0.714136 * 255.0 / 224.0 * red : light + 1.772 * 255.0 / 224.0 * blue;
    return std::clamp(value, 0.0, 255.0);
}

void colours() {
    const auto flat = [](const std::uint8_t y, const std::uint8_t u, const std::uint8_t v) {
        std::vector<std::uint8_t> out;
        movie_rgba({&y, &u, &v, nullptr, 1, 1, 1, 0}, 1, 1, out);
        return out;
    };
    using Pixel = std::vector<std::uint8_t>;
    check(flat(16, 128, 128) == Pixel{0, 0, 0, 255}, "limited-range black");
    check(flat(235, 128, 128) == Pixel{255, 255, 255, 255}, "limited-range white");
    check(flat(0, 128, 128) == Pixel{0, 0, 0, 255} && flat(255, 128, 128) == Pixel{255, 255, 255, 255}, "values outside the range are held");
    check(flat(126, 128, 128) == Pixel{128, 128, 128, 255}, "grey stays grey");
    check(flat(81, 90, 240) == Pixel{254, 0, 0, 255}, "red");
    check(flat(41, 240, 110) == Pixel{0, 0, 255, 255}, "blue");

    // Every pixel of odd and even sizes against the weights written out, with strides wider than the picture.
    std::mt19937 random(1214);
    for (const auto& [width, height] : std::vector<std::pair<int, int>>{{1, 1}, {2, 2}, {3, 5}, {8, 6}, {17, 9}, {1, 8}}) {
        const int half_width = (width + 1) / 2, half_height = (height + 1) / 2, stride = width + 3, half_stride = half_width + 5;
        std::vector<std::uint8_t> y(static_cast<std::size_t>(stride * height)), a(y.size()), u(static_cast<std::size_t>(half_stride * half_height)), v(u.size());
        for (auto* plane : {&y, &a, &u, &v}) for (auto& value : *plane) value = static_cast<std::uint8_t>(random() & 255U);
        std::vector<std::uint8_t> out;
        movie_rgba({y.data(), u.data(), v.data(), a.data(), stride, half_stride, half_stride, stride},
                   static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), out);
        bool good = out.size() == static_cast<std::size_t>(width * height * 4);
        for (int py = 0; good && py < height; ++py) for (int px = 0; px < width; ++px) {
            const auto sample = [&](const std::vector<std::uint8_t>& plane, int cx, int cy) {
                cx = std::clamp(cx, 0, half_width - 1); cy = std::clamp(cy, 0, half_height - 1);
                return static_cast<double>(plane[static_cast<std::size_t>(cy * half_stride + cx)]);
            };
            const auto enlarged = [&](const std::vector<std::uint8_t>& plane) {
                const int cx = px / 2, cy = py / 2, sx = (px & 1) != 0 ? 1 : -1, sy = (py & 1) != 0 ? 1 : -1;
                return (9 * sample(plane, cx, cy) + 3 * sample(plane, cx + sx, cy) + 3 * sample(plane, cx, cy + sy) + sample(plane, cx + sx, cy + sy)) / 16 - 128;
            };
            const double light = 255.0 / 219.0 * (y[static_cast<std::size_t>(py * stride + px)] - 16.0);
            const auto* pixel = out.data() + (py * width + px) * 4;
            for (int channel = 0; channel < 3; ++channel)
                good = good && std::fabs(pixel[channel] - wanted(light, enlarged(u), enlarged(v), channel)) <= 0.51;
            good = good && pixel[3] == a[static_cast<std::size_t>(py * stride + px)];
        }
        check(good, "colour conversion of " + std::to_string(width) + " x " + std::to_string(height));
    }
}

void samples() {
    std::vector<std::int16_t> out;
    const std::vector<float> in{0.0F, 1.0F, -1.0F, 4.0F, -4.0F, 0.5F, 0.49F / 32768.0F, 0.51F / 32768.0F, -0.51F / 32768.0F,
                                std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    movie_pcm16(in, out);
    check(out == std::vector<std::int16_t>{0, 32767, -32768, 32767, -32768, 16384, 0, 1, -1, 32767, -32768, 0}, "16-bit sound");
    movie_pcm16({}, out);
    check(out.empty(), "no sound");
}

// ---- the viewer's class against the stand-in library

std::vector<std::byte> fixture(const unsigned mode, const bool alpha = false, const bool sound = false, const std::uint32_t width = 2) {
    std::vector<std::byte> movie(sound ? 80 : 68);
    const auto put = [&](const std::size_t at, const std::uint32_t value) {
        for (std::size_t i = 0; i < 4; ++i) movie[at + i] = static_cast<std::byte>((value >> (8U * i)) & 0xffU);
    };
    const auto size = static_cast<std::uint32_t>(movie.size());
    const std::size_t table = sound ? 56 : 44;
    put(0, 0x694b4942U); put(4, size - 8); put(8, 2); put(12, 8); put(16, 2); put(20, width); put(24, 4); put(28, 30); put(32, 1);
    put(36, alpha ? 0x00100000U : 0U); put(40, sound ? 1U : 0U);
    if (sound) { put(44, 192000); put(48, 48000U | (0x7000U << 16U)); put(52, 0); }
    put(table, size - 12); put(table + 4, size - 8); put(table + 8, size);
    movie.back() = static_cast<std::byte>(mode);
    return movie;
}

int contracts(const fs::path& fake, const fs::path& other, const fs::path& incomplete, const fs::path& scratch) {
    colours();
    samples();

    check(movie_decoder_choice("library") == MovieDecoderChoice::library && movie_decoder_choice("helper") == MovieDecoderChoice::helper
              && movie_decoder_choice("cache") == MovieDecoderChoice::cache && movie_decoder_choice("") == MovieDecoderChoice::automatic
              && movie_decoder_choice("x") == MovieDecoderChoice::automatic, "the developer switch");

    std::string problem;
    check(!MovieLibrary::load((scratch / "missing").u8string(), problem) && problem == "not installed", "a missing library is not installed");
    check(!MovieLibrary::load(u8"relative", problem) && problem == "not installed", "only absolute folders");
    check(!MovieLibrary::load(other.parent_path().u8string(), problem) && problem.find("another version") != std::string::npos, "another interface number is refused");
    check(!MovieLibrary::load(incomplete.parent_path().u8string(), problem) && problem.find("incomplete") != std::string::npos, "a missing function is refused");
    std::error_code error;
    fs::create_directories(scratch / "broken", error);
    { std::ofstream(scratch / "broken" / MovieLibrary::file_name(), std::ios::binary) << "not a library"; }
    check(!MovieLibrary::load((scratch / "broken").u8string(), problem) && problem.find("does not load") != std::string::npos, "a damaged library is refused");

    const auto library = MovieLibrary::load(fake.parent_path().u8string(), problem);
    check(library != nullptr && problem.empty(), "the stand-in library loads: " + problem);
    if (!library) return EXIT_FAILURE;
    const auto open = [&](std::vector<std::byte> movie, std::shared_ptr<std::atomic_bool> cancelled = running()) {
        return library->open(movie, std::move(cancelled));
    };

    if (auto movie = open(fixture(0, true, true))) {
        BinkFrame frame;
        const bool first = movie->next(frame);
        check(first && frame.width == 2 && frame.height == 4 && frame.rate_numerator == 30 && frame.rate_denominator == 1
                  && frame.selected_frame == 1 && frame.total_frames == 2 && frame.rgba.size() == 32 && frame.rgba[0] == 1 && frame.rgba[3] == 77, "the first frame");
        check(frame.audio_rate == 48000 && frame.audio_channels == 2 && !frame.audio_unavailable
                  && frame.pcm == std::vector<std::int16_t>{-32768, 32767, 16384, -16384}, "the first frame's sound");
        check(movie->next(frame) && frame.selected_frame == 2 && frame.rgba[0] == 2 && frame.pcm.empty(), "the second frame has no sound");
        check(movie->next(frame) && frame.selected_frame == 1 && frame.rgba[0] == 1 && frame.pcm.size() == 4, "after the last frame comes the first");
    } else check(false, "a good movie opens");
    if (auto movie = open(fixture(0))) {
        BinkFrame frame;
        check(movie->next(frame) && frame.rgba[3] == 255 && frame.audio_rate == 0 && !frame.audio_unavailable, "an opaque movie without sound");
    } else check(false, "an opaque movie opens");
    if (auto movie = open(fixture(3, false, true))) {
        BinkFrame frame;
        check(movie->next(frame) && frame.audio_rate == 0 && frame.pcm.empty() && frame.audio_unavailable, "a track that does not open plays the picture silently");
    } else check(false, "a movie with an unreadable track opens");

    auto refused = fixture(1);
    const auto kept = refused;
    check(!library->open(refused, running()) && refused == kept, "a refused movie leaves its bytes for the next decoder");
    check(!open(fixture(2)), "other facts than the header's are refused");
    check(!open(fixture(0, false, false, EAWR_MOVIE_MAX_WIDTH + 16)), "a movie wider than the limit is refused");
    check(!open(std::vector<std::byte>(68)), "bytes that are no movie are refused");
    const auto fails_at = [&](const unsigned mode, const int good_frames, const std::string& what) {
        auto movie = open(fixture(mode));
        BinkFrame frame;
        int count = 0;
        while (movie && count < 10 && movie->next(frame)) ++count;
        check(movie != nullptr && count == good_frames, what);
    };
    fails_at(4, 1, "a damaged frame ends the movie");
    fails_at(5, 0, "a row shorter than the picture is refused");
    fails_at(6, 0, "a frame number past the end is refused");
    fails_at(7, 0, "sound without samples is refused");
    fails_at(8, 2, "a movie that cannot start again ends");

    auto cancelled = running();
    if (auto movie = open(fixture(0), cancelled)) {
        BinkFrame frame;
        check(movie->next(frame), "a running movie decodes");
        *cancelled = true;
        check(!movie->next(frame), "a cancelled movie stops");
    } else check(false, "a movie opens before it is cancelled");
    check(!open(fixture(0), cancelled), "a cancelled movie does not open");

    // HMV-03: the order, and what the developer switch leaves of it.
    struct Marked final : BinkDecoder { bool next(BinkFrame& frame) override { frame.selected_frame = 99; return true; } };
    int asked = 0;
    std::size_t received = 0;
    const BinkSourceFactory helper = [&](std::vector<std::byte> source, std::shared_ptr<std::atomic_bool>) -> std::unique_ptr<BinkDecoder> {
        ++asked; received = source.size();
        return std::make_unique<Marked>();
    };
    const auto played_by = [&](const BinkSourceFactory& factory, const unsigned mode) -> std::string {
        if (!factory) return "cache";
        auto movie = factory(fixture(mode), running());
        BinkFrame frame;
        if (!movie || !movie->next(frame)) return "nobody";
        return frame.selected_frame == 99 ? "helper" : "library";
    };
    using Choice = MovieDecoderChoice;
    check(played_by(movie_decoder_factory(Choice::automatic, library, helper), 0) == "library" && asked == 0, "the library comes first");
    check(played_by(movie_decoder_factory(Choice::automatic, library, helper), 1) == "helper" && asked == 1 && received == 68, "the helper gets what the library refuses, whole");
    check(played_by(movie_decoder_factory(Choice::automatic, nullptr, helper), 0) == "helper", "without the library the helper plays");
    check(played_by(movie_decoder_factory(Choice::automatic, library, {}), 1) == "nobody", "a refused movie without a helper fails");
    check(played_by(movie_decoder_factory(Choice::automatic, nullptr, {}), 0) == "cache", "without either the cache is next");
    check(played_by(movie_decoder_factory(Choice::library, library, helper), 1) == "nobody", "the switch to the library leaves the helper out");
    check(played_by(movie_decoder_factory(Choice::helper, library, helper), 0) == "helper", "the switch to the helper");
    check(played_by(movie_decoder_factory(Choice::cache, library, helper), 0) == "cache", "the switch to the cache");

    // The log's line on the same order.
    check(movie_ways(Choice::automatic, library.get(), "", true) == "EAWR movies: decoder library (fake), then the game's own Bink DLL, then converted movies", "all three ways");
    check(movie_ways(Choice::automatic, nullptr, "not installed", false) == "EAWR movies: no decoder library (not installed), then converted movies", "the missing library and why");
    check(movie_ways(Choice::library, library.get(), "", true) == "EAWR movies: decoder library (fake) (only this way: EAWR_MOVIE_DECODER)", "one way named");
    check(movie_ways(Choice::helper, nullptr, "", true) == "EAWR movies: the game's own Bink DLL (only this way: EAWR_MOVIE_DECODER)"
              && movie_ways(Choice::cache, nullptr, "", true) == "EAWR movies: converted movies (only this way: EAWR_MOVIE_DECODER)", "the other two alone");
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

// ---- the real library

std::shared_ptr<const MovieLibrary> package(const fs::path& fallback) {
    const auto named = environment("EAWR_MOVIE_DECODER_TEST_PACKAGE");
    const auto folder = (named.empty() ? fallback : fs::path(named)) / "bin";
    if (!fs::is_regular_file(folder / MovieLibrary::file_name())) {
        if (!named.empty()) check(false, "EAWR_MOVIE_DECODER_TEST_PACKAGE holds no movie decoder package");
        return {};
    }
    std::string problem;
    auto library = MovieLibrary::load(folder.u8string(), problem);
    check(library != nullptr, "the packaged library loads: " + problem);
    return library;
}

bool near_colour(const BinkFrame& frame, const std::uint32_t x, const bink_test::Block& block, const bool alpha) {
    const double light = 255.0 / 219.0 * (block.luma - 16.0);
    for (std::uint32_t y = 0; y < frame.height; ++y) {
        const auto* pixel = frame.rgba.data() + (static_cast<std::size_t>(y) * frame.width + x) * 4;
        for (int channel = 0; channel < 3; ++channel)
            if (std::fabs(pixel[channel] - wanted(light, block.blue - 128.0, block.red - 128.0, channel)) > 0.51) return false;
        if (pixel[3] != (alpha ? block.alpha : 255)) return false;
    }
    return true;
}

int written_movies(const MovieLibrary& library) {
    const bink_test::Block red{81, 90, 240, 255}, blue{41, 240, 110, 0}, grey{126, 128, 128, 130}, dark{30, 120, 135, 7};
    for (const bool alpha : {false, true}) for (const auto& [rate, channels] : std::vector<std::pair<std::uint32_t, std::uint32_t>>{{0, 0}, {44100, 2}, {22050, 1}, {48000, 2}}) {
        bink_test::Movie movie;
        movie.alpha = alpha; movie.sound_rate = rate; movie.sound_channels = channels;
        movie.frames = {{red, blue, false, 2000.0F}, {{}, {}, true, 2000.0F}, {grey, dark, false, 0.0F}};
        const auto name = std::string(alpha ? "alpha" : "opaque") + " movie, sound " + std::to_string(rate);
        auto bytes = bink_test::write(movie);
        auto decoder = library.open(bytes, running());
        check(decoder != nullptr, name + " opens");
        if (!decoder) continue;
        std::vector<BinkFrame> frames(6);
        bool decoded = true;
        for (auto& frame : frames) decoded = decoded && decoder->next(frame);
        check(decoded, name + " decodes twice through");
        if (!decoded) continue;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const auto& source = movie.frames[i % 3 == 2 ? 2 : 0];
            check(frames[i].selected_frame == i % 3 + 1 && near_colour(frames[i], 0, source.left, alpha)
                      && near_colour(frames[i], movie.width - 1, source.right, alpha), name + ": colours of frame " + std::to_string(i + 1));
            if (i >= 3) check(frames[i].rgba == frames[i - 3].rgba && frames[i].pcm == frames[i - 3].pcm, name + ": the second round equals the first");
            check(!frames[i].audio_unavailable && frames[i].audio_rate == rate && frames[i].audio_channels == channels, name + ": sound facts");
        }
        if (rate == 0) continue;
        const std::size_t length = rate < 44100 ? 1024 : 2048;
        check(frames[0].pcm.size() == (length - length / 16) * channels, name + ": sound length");
        check(movie_audio::peak(frames[0].pcm) > 10 && movie_audio::peak(frames[2].pcm) <= movie_audio::peak(frames[0].pcm), name + ": the sound is heard");
        check(std::abs(frames[2].pcm.back()) <= 1, name + ": the last block is silent at its end");
    }
    bink_test::Movie wide;
    wide.frames = {{red, blue, false, 0.0F}};
    for (const auto& [width, height] : std::vector<std::pair<std::uint32_t, std::uint32_t>>{{1920, 1088}, {1936, 1088}, {1920, 1104}}) {
        wide.width = width; wide.height = height;
        auto bytes = bink_test::write(wide);
        auto decoder = library.open(bytes, running());
        BinkFrame frame;
        if (width == 1920 && height == 1088) check(decoder && decoder->next(frame) && near_colour(frame, 0, red, false), "the largest size plays");
        else check(decoder == nullptr, "a size over the limit is refused");
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Each damaged movie must end by itself, with an error or with every frame decoded; a crash or a hang fails the test.
void damaged_movies(const MovieLibrary& library) {
    bink_test::Movie movie;
    movie.width = 64; movie.height = 48; movie.alpha = true; movie.sound_rate = 44100; movie.sound_channels = 2;
    for (int i = 0; i < 6; ++i) movie.frames.push_back({{static_cast<std::uint8_t>(40 * i), 100, 200, 255}, {90, 30, 60, 9}, i == 3, 900.0F});
    const auto good = bink_test::write(movie);
    std::mt19937 random(1214);
    int refused = 0, failed = 0, whole = 0;
    for (int round = 0; round < 2000; ++round) {
        auto bytes = good;
        const auto any = [&](const std::size_t limit) { return static_cast<std::size_t>(random() % limit); };
        if (round % 4 == 0) {
            // Cut, with the length in the header made to fit, so that more than the first check sees it.
            bytes.resize(100 + any(bytes.size() - 100));
            const auto length = static_cast<std::uint32_t>(bytes.size() - 8);
            for (std::size_t i = 0; i < 4; ++i) bytes[4 + i] = static_cast<std::byte>((length >> (8U * i)) & 0xffU);
        } else if (round % 4 == 1) {
            for (std::size_t i = any(6) + 1; i != 0; --i) bytes[any(std::min<std::size_t>(bytes.size(), 100))] = static_cast<std::byte>(random() & 0xffU);
        } else {
            for (std::size_t i = any(60) + 1; i != 0; --i) bytes[84 + any(bytes.size() - 84)] = static_cast<std::byte>(random() & 0xffU);
        }
        auto decoder = library.open(bytes, running());
        if (!decoder) { ++refused; continue; }
        BinkFrame frame;
        int count = 0;
        while (count < 12 && decoder->next(frame)) ++count;
        ++(count == 12 ? whole : failed);
    }
    std::cout << "damaged movies: " << refused << " refused, " << failed << " ended with an error, " << whole << " played\n";
    check(refused > 0 && failed > 0, "the damage reaches the header check and the decoder");
}

struct Entry { std::string name; fs::path file; std::uint64_t at{}, size{}; };

void list_archive(const fs::path& file, std::vector<Entry>& out) {
    std::ifstream in(file, std::ios::binary);
    const auto number = [&](const int bytes) {
        std::uint32_t value{};
        for (int i = 0; i < bytes; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>(in.get())) << (8 * i);
        return value;
    };
    const auto names = number(4), files = number(4);
    if (!in || names > 1'000'000 || files > 1'000'000) return;
    std::vector<std::string> list(names);
    for (auto& name : list) {
        name.resize(number(2));
        in.read(name.data(), static_cast<std::streamsize>(name.size()));
        if (!in) return;
    }
    for (std::uint32_t i = 0; i < files; ++i) {
        (void)number(4); (void)number(4);
        const auto size = number(4), at = number(4), name = number(4);
        if (!in) return;
        if (name < list.size()) out.push_back({list[name], file, at, size});
    }
}

bool is_movie(std::string name) {
    for (auto& letter : name) if (letter >= 'A' && letter <= 'Z') letter = static_cast<char>(letter - 'A' + 'a');
    return name.size() > 4 && name.ends_with(".bik");
}

int game_movies(const MovieLibrary& library, const fs::path& root) {
    std::vector<Entry> entries;
    std::error_code error;
    for (const char* layer : {"GameData", "corruption", "EAWX"}) { // the GOG edition names the expansion EAWX
        for (auto it = fs::recursive_directory_iterator(root / layer, fs::directory_options::skip_permission_denied, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
            if (!it->is_regular_file(error)) continue;
            auto extension = it->path().extension().string();
            if (extension == ".meg" || extension == ".MEG") list_archive(it->path(), entries);
            else if (is_movie(it->path().filename().string())) entries.push_back({it->path().filename().string(), it->path(), 0, it->file_size(error)});
        }
        error.clear();
    }
    int played = 0, skipped = 0;
    for (const auto& entry : entries) {
        if (!is_movie(entry.name)) continue;
        std::vector<std::byte> bytes(static_cast<std::size_t>(entry.size));
        std::ifstream in(entry.file, std::ios::binary);
        in.seekg(static_cast<std::streamoff>(entry.at));
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        BinkMetadata facts;
        if (!in || !admit_bink(bytes, 256ULL * 1024 * 1024, facts)) { ++skipped; continue; }
        auto decoder = library.open(bytes, running());
        BinkFrame frame;
        std::uint32_t count = 0;
        std::uint64_t heard = 0;
        while (decoder && count < facts.frames && decoder->next(frame) && frame.selected_frame == count + 1) { ++count; heard += frame.pcm.size(); }
        check(count == facts.frames, entry.name + " stopped after " + std::to_string(count) + " of " + std::to_string(facts.frames) + " frames");
        if (bink_audio_playable(facts)) {
            const double seconds = static_cast<double>(heard) / facts.audio_channels / facts.audio_rate;
            const double length = static_cast<double>(facts.frames) * facts.rate_denominator / facts.rate_numerator;
            check(std::fabs(seconds - length) < 1.5, entry.name + ": " + std::to_string(seconds) + " s of sound for " + std::to_string(length) + " s");
        }
        ++played;
    }
    std::cout << "the player's movies: " << played << " decoded to the end, " << skipped << " outside the header check\n";
    if (played == 0 && skipped == 0) return 77;
    check(played > 0, "at least one movie plays");
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (arguments.size() == 5 && arguments[0] == "--contracts") {
        const int result = contracts(arguments[1], arguments[2], arguments[3], arguments[4]);
        if (result == EXIT_SUCCESS) std::cout << "movie library contracts passed\n";
        return result;
    }
    if (arguments.size() != 2 || (arguments[0] != "--package" && arguments[0] != "--game-data")) return EXIT_FAILURE;
    const auto root = environment("EAWR_EAW_GAME_ROOT");
    if (arguments[0] == "--game-data" && root.empty()) {
        std::cout << "SKIPPED: set EAWR_EAW_GAME_ROOT to a FoC installation\n";
        return 77;
    }
    const auto library = package(arguments[1]);
    if (!library) {
        if (failures != 0) return EXIT_FAILURE;
        std::cout << "SKIPPED: no movie decoder package\n";
        return 77;
    }
    if (arguments[0] == "--game-data") return game_movies(*library, root);
    damaged_movies(*library);
    return written_movies(*library);
}
