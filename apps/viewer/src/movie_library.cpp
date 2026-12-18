#include "movie_library.hpp"
#include "../../movie_decoder/eawr_movie.h"
#include "ui/bink_protocol.hpp"
#include "ui/movie_convert.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <utility>

namespace eawr::presentation::godot_backend {
struct MovieLibrary::Calls {
    void* module{};
    eawr_movie_open_fn open{};
    eawr_movie_get_facts_fn facts{};
    eawr_movie_next_fn next{};
    eawr_movie_rewind_fn rewind{};
    eawr_movie_close_fn close{};
};

namespace {
#ifdef _WIN32
std::string setting(const char* name) {
    char value[16]{};
    const DWORD length = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
    return length < sizeof(value) ? std::string(value, length) : std::string{};
}
void* open_module(const std::filesystem::path& file) {
    return reinterpret_cast<void*>(LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
}
void close_module(void* module) { FreeLibrary(static_cast<HMODULE>(module)); }
template <class T> bool lookup(void* module, const char* name, T& function) {
    const FARPROC raw = GetProcAddress(static_cast<HMODULE>(module), name);
    static_assert(sizeof(function) == sizeof(raw));
    std::memcpy(&function, &raw, sizeof(function));
    return raw != nullptr;
}
std::filesystem::path own_folder() {
    static const int here = 0;
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&here), &module)) return {};
    std::wstring name(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, name.data(), static_cast<DWORD>(name.size()));
    if (length == 0 || length >= name.size()) return {};
    name.resize(length);
    return std::filesystem::path(name).parent_path();
}
#else
std::string setting(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string{};
}
void* open_module(const std::filesystem::path& file) { return dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL); }
void close_module(void* module) { (void)dlclose(module); }
template <class T> bool lookup(void* module, const char* name, T& function) {
    void* raw = dlsym(module, name);
    static_assert(sizeof(function) == sizeof(raw));
    std::memcpy(&function, &raw, sizeof(function));
    return raw != nullptr;
}
std::filesystem::path own_folder() {
    static const int here = 0;
    Dl_info info{};
    if (dladdr(&here, &info) == 0 || info.dli_fname == nullptr) return {};
    std::error_code error;
    const auto file = std::filesystem::absolute(info.dli_fname, error);
    return error ? std::filesystem::path{} : file.parent_path();
}
#endif

class LibraryMovie final : public BinkDecoder {
public:
    LibraryMovie(std::shared_ptr<const MovieLibrary> library, const MovieLibrary::Calls& calls, std::vector<std::byte> source,
                 const BinkMetadata& metadata, std::shared_ptr<std::atomic_bool> cancelled)
        : library_(std::move(library)), calls_(calls), source_(std::move(source)), metadata_(metadata), cancelled_(std::move(cancelled)) {
        trace_ = setting("EAWR_BINK_TRACE") == "1";
    }
    ~LibraryMovie() override { if (movie_ != nullptr) calls_.close(movie_); }
    LibraryMovie(const LibraryMovie&) = delete;
    LibraryMovie& operator=(const LibraryMovie&) = delete;

    bool start() {
        const eawr_movie_source source{this, static_cast<std::int64_t>(source_.size()), read, seek};
        eawr_movie_facts facts{};
        if (calls_.open(&source, &movie_) != EAWR_MOVIE_OK || movie_ == nullptr || calls_.facts(movie_, &facts) != EAWR_MOVIE_OK
            || facts.width != metadata_.width || facts.height != metadata_.height || facts.frames != metadata_.frames) return false;
        alpha_ = facts.alpha != 0;
        sound_ = bink_audio_playable(metadata_) && facts.sound_rate == metadata_.audio_rate
            && facts.sound_channels == metadata_.audio_channels;
        return true;
    }
    // Gives the bytes back after a refused start.
    std::vector<std::byte> release() {
        if (movie_ != nullptr) calls_.close(movie_);
        movie_ = nullptr;
        return std::move(source_);
    }
    bool next(BinkFrame& frame) override {
        if (cancelled_->load()) return false;
        eawr_movie_frame picture{};
        auto result = calls_.next(movie_, &picture);
        // After the last frame the first one follows; whoever plays the movie once stops by the frame number.
        if (result == EAWR_MOVIE_END && calls_.rewind(movie_) == EAWR_MOVIE_OK) result = calls_.next(movie_, &picture);
        if (result != EAWR_MOVIE_OK || !usable(picture)) return false;
        frame.width = metadata_.width; frame.height = metadata_.height;
        frame.rate_numerator = metadata_.rate_numerator; frame.rate_denominator = metadata_.rate_denominator;
        frame.total_frames = metadata_.frames;
        frame.selected_frame = picture.number;
        if (trace_) {
            if (picture.number <= 3) first_[picture.number - 1] = picture.number;
            if (picture.number == metadata_.frames) last_ = picture.number;
            std::copy(std::begin(first_), std::end(first_), std::begin(frame.trace_first));
            frame.trace_last = last_;
        }
        movie_rgba({picture.luma, picture.blue, picture.red, picture.alpha, picture.luma_stride, picture.blue_stride,
                    picture.red_stride, picture.alpha_stride}, frame.width, frame.height, frame.rgba);
        frame.pcm.clear();
        if (sound_) {
            frame.audio_rate = metadata_.audio_rate; frame.audio_channels = metadata_.audio_channels;
            movie_pcm16({picture.sound, static_cast<std::size_t>(picture.sound_frames) * metadata_.audio_channels}, frame.pcm);
        }
        frame.audio_unavailable = metadata_.audio_tracks != 0 && !sound_;
        return !cancelled_->load();
    }

private:
    [[nodiscard]] bool usable(const eawr_movie_frame& picture) const {
        const auto width = static_cast<std::int64_t>(metadata_.width), half = (width + 1) / 2;
        return picture.number != 0 && picture.number <= metadata_.frames && picture.luma != nullptr && picture.blue != nullptr
            && picture.red != nullptr && (picture.alpha != nullptr) == alpha_ && picture.luma_stride >= width
            && picture.blue_stride >= half && picture.red_stride >= half && (!alpha_ || picture.alpha_stride >= width)
            && (picture.sound_frames == 0 || picture.sound != nullptr);
    }
    static std::int32_t read(void* user, std::uint8_t* to, const std::int32_t size) {
        auto& self = *static_cast<LibraryMovie*>(user);
        if (self.cancelled_->load() || size < 0) return -1;
        const auto count = std::min(static_cast<std::size_t>(size), self.source_.size() - self.position_);
        if (count != 0) std::memcpy(to, self.source_.data() + self.position_, count);
        self.position_ += count;
        return static_cast<std::int32_t>(count);
    }
    static std::int64_t seek(void* user, const std::int64_t position) {
        auto& self = *static_cast<LibraryMovie*>(user);
        if (position < 0 || static_cast<std::uint64_t>(position) > self.source_.size()) return -1;
        self.position_ = static_cast<std::size_t>(position);
        return position;
    }
    std::shared_ptr<const MovieLibrary> library_;
    const MovieLibrary::Calls& calls_;
    std::vector<std::byte> source_;
    std::size_t position_{};
    BinkMetadata metadata_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    eawr_movie* movie_{};
    bool alpha_{}, sound_{}, trace_{};
    std::uint32_t first_[3]{}, last_{};
};
} // namespace

MovieDecoderChoice movie_decoder_choice(const std::string_view value) {
    if (value == "library") return MovieDecoderChoice::library;
    if (value == "helper") return MovieDecoderChoice::helper;
    if (value == "cache") return MovieDecoderChoice::cache;
    return MovieDecoderChoice::automatic;
}
MovieDecoderChoice movie_decoder_choice() { return movie_decoder_choice(setting("EAWR_MOVIE_DECODER")); }

const char* MovieLibrary::file_name() {
#if defined(_WIN32)
    return "eawr_movie.dll";
#elif defined(__APPLE__)
    return "libeawr_movie.dylib";
#else
    return "libeawr_movie.so";
#endif
}

MovieLibrary::MovieLibrary() : calls_(std::make_unique<Calls>()) {}
MovieLibrary::~MovieLibrary() { if (calls_->module != nullptr) close_module(calls_->module); }

std::shared_ptr<const MovieLibrary> MovieLibrary::load(std::u8string_view name, std::string& problem) {
    problem.clear();
    const std::filesystem::path folder(name);
    std::error_code error;
    const auto file = folder / file_name();
    if (!folder.is_absolute() || !std::filesystem::is_regular_file(file, error)) {
        problem = "not installed";
        return {};
    }
    const std::shared_ptr<MovieLibrary> library(new MovieLibrary);
    auto& calls = *library->calls_;
    calls.module = open_module(file);
    if (calls.module == nullptr) {
        problem = "the library or one of the FFmpeg libraries beside it does not load";
        return {};
    }
    eawr_movie_interface_fn number{};
    if (!lookup(calls.module, "eawr_movie_interface", number) || number() != EAWR_MOVIE_INTERFACE) {
        problem = "the library belongs to another version of the game";
        return {};
    }
    if (!lookup(calls.module, "eawr_movie_open", calls.open) || !lookup(calls.module, "eawr_movie_get_facts", calls.facts)
        || !lookup(calls.module, "eawr_movie_next", calls.next) || !lookup(calls.module, "eawr_movie_rewind", calls.rewind)
        || !lookup(calls.module, "eawr_movie_close", calls.close)) {
        problem = "the library is incomplete";
        return {};
    }
    if (eawr_movie_about_fn about{}; lookup(calls.module, "eawr_movie_about", about)) {
        const std::string text = about() != nullptr ? about() : "";
        library->about_ = text.substr(0, text.find('\n'));
    }
    return library;
}

namespace {
struct Installed { std::shared_ptr<const MovieLibrary> library; std::string problem; };
const Installed& installed_library() {
    static const Installed result = [] {
        Installed found;
        std::u8string folder;
        try {
            folder = own_folder().u8string();
        } catch (const std::exception&) {
            found.problem = "its folder has no readable name";
            return found;
        }
        found.library = MovieLibrary::load(folder, found.problem);
        return found;
    }();
    return result;
}
} // namespace

std::shared_ptr<const MovieLibrary> MovieLibrary::installed() { return installed_library().library; }
const std::string& MovieLibrary::installed_problem() { return installed_library().problem; }

std::string movie_ways(const MovieDecoderChoice choice, const MovieLibrary* library, const std::string& problem, const bool helper) {
    const bool any = choice == MovieDecoderChoice::automatic;
    std::string line = "EAWR movies: ";
    if (any || choice == MovieDecoderChoice::library)
        line += library != nullptr ? "decoder library (" + library->about() + ")" : "no decoder library (" + problem + ")";
    if (helper && (any || choice == MovieDecoderChoice::helper)) line += std::string(any ? ", then " : "") + "the game's own Bink DLL";
    if (any || choice == MovieDecoderChoice::cache) line += std::string(any ? ", then " : "") + "converted movies";
    if (!any) line += " (only this way: EAWR_MOVIE_DECODER)";
    return line;
}

std::unique_ptr<BinkDecoder> MovieLibrary::open(std::vector<std::byte>& source, std::shared_ptr<std::atomic_bool> cancelled) const {
    BinkMetadata metadata;
    if (!cancelled || cancelled->load() || !admit_bink(source, bink_memory_budget, metadata)
        || metadata.width > EAWR_MOVIE_MAX_WIDTH || metadata.height > EAWR_MOVIE_MAX_HEIGHT) return {};
    auto movie = std::make_unique<LibraryMovie>(shared_from_this(), *calls_, std::move(source), metadata, std::move(cancelled));
    if (!movie->start()) {
        source = movie->release();
        return {};
    }
    return movie;
}

BinkSourceFactory movie_decoder_factory(const MovieDecoderChoice choice, std::shared_ptr<const MovieLibrary> library, BinkSourceFactory helper) {
    if (choice == MovieDecoderChoice::helper || choice == MovieDecoderChoice::cache) library.reset();
    if (choice == MovieDecoderChoice::library || choice == MovieDecoderChoice::cache) helper = {};
    if (!library && !helper) return {};
    return [library = std::move(library), helper = std::move(helper)](std::vector<std::byte> source, std::shared_ptr<std::atomic_bool> cancelled)
               -> std::unique_ptr<BinkDecoder> {
        if (library) {
            if (auto decoder = library->open(source, cancelled)) return decoder;
        }
        return helper ? helper(std::move(source), std::move(cancelled)) : nullptr;
    };
}
} // namespace eawr::presentation::godot_backend
