#include "eawr/platform/effect_attempts.hpp"

#include "eawr/core/sha256.hpp"
#include "exclusive_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <system_error>
#include <thread>
#include <utility>

namespace eawr::platform {
namespace {
namespace fs = std::filesystem;

constexpr std::size_t key_size = 64;
constexpr std::string_view running_suffix = ".running", failed_suffix = ".failed";
constexpr std::size_t folder_entries = 8192; // one per effect that failed; more than that is not read
constexpr auto scan_wait = std::chrono::seconds(2);

fs::path path_of(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool is_key(const std::string_view text) {
    return text.size() == key_size && std::all_of(text.begin(), text.end(), [](const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// A file name of ours is plain ASCII; any other gives an empty text.
std::string ascii(const fs::path& name) {
    std::string text;
    for (const auto c : name.native()) {
        if (static_cast<std::uint32_t>(c) > 127U) return {};
        text.push_back(static_cast<char>(c));
    }
    return text;
}

// The key a file name starts with, when it is one of ours with this ending.
std::string key_in(const std::string_view name, const std::string_view suffix) {
    if (name.size() < key_size + suffix.size() || !name.ends_with(suffix) || !is_key(name.substr(0, key_size))) return {};
    return std::string(name.substr(0, key_size));
}

ExclusiveFile take_turn(const std::string& path) {
    const auto until = std::chrono::steady_clock::now() + scan_wait;
    for (;;) {
        auto file = ExclusiveFile::open(path, true);
        if (file.state() != ExclusiveFile::State::busy || std::chrono::steady_clock::now() >= until) return file;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

struct Running final {
    ExclusiveFile file;
    explicit Running(ExclusiveFile held) : file(std::move(held)) {}
    ~Running() { file.remove(); }
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;
};
} // namespace

std::string EffectAttempts::key(const std::string_view effect_sha256, const std::string_view package_sha256) {
    const auto text = "eawr-effect-attempt/1:" + std::string(effect_sha256) + ":" + std::string(package_sha256);
    return core::sha256_hex({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

EffectAttempts::EffectAttempts(const std::string& folder_utf8) : folder_(folder_utf8) {
    if (folder_.empty()) return;
    std::error_code error;
    fs::create_directories(path_of(folder_), error);
    if (!plain_directory(folder_)) return;
    // Looking at a marker locks it for a moment. One reader at a time, so that no reader takes another's look for work.
    const auto turn = take_turn(folder_ + "/.scan");
    usable_ = turn.held() || turn.state() == ExclusiveFile::State::busy;
    std::vector<std::string> markers;
    std::size_t seen = 0;
    for (fs::directory_iterator at(path_of(folder_), error), end; !error && at != end && seen < folder_entries; at.increment(error), ++seen) {
        const auto name = ascii(at->path().filename());
        if (auto key = key_in(name, failed_suffix); !key.empty()) {
            if (plain_file(folder_ + "/" + name)) failed_.push_back(std::move(key));
        } else if (turn.held() && !key_in(name, running_suffix).empty() && plain_file(folder_ + "/" + name)) {
            markers.push_back(name);
        }
    }
    for (const auto& marker : markers) {
        auto left = ExclusiveFile::open(folder_ + "/" + marker);
        if (!left.held()) continue; // a window at work, or finished just now
        auto key = key_in(marker, running_suffix);
        const auto record = folder_ + "/" + key + std::string(failed_suffix);
        // The marker goes only once its lasting record is there; otherwise the next start finds it again.
        if (ExclusiveFile::create(record).held() || plain_file(record)) left.remove();
        failed_.push_back(std::move(key));
    }
    std::sort(failed_.begin(), failed_.end());
    failed_.erase(std::unique(failed_.begin(), failed_.end()), failed_.end());
}

bool EffectAttempts::failed(const std::string_view key) const {
    return std::binary_search(failed_.begin(), failed_.end(), key, std::less<>{});
}

void EffectAttempts::remember(const std::string_view key) const {
    if (!usable_ || !is_key(key) || !plain_directory(folder_)) return;
    // Empty and lasting, as for a marker without its process; a record that is there already stays.
    static_cast<void>(ExclusiveFile::create(folder_ + "/" + std::string(key) + std::string(failed_suffix)));
}

std::shared_ptr<void> EffectAttempts::begin(const std::string_view key) const {
    if (!usable_ || !is_key(key) || !plain_directory(folder_)) return nullptr;
    // A name of its own for each piece of work, so two windows on one effect do not share a marker.
    auto file = ExclusiveFile::create(folder_ + "/" + std::string(key) + "-" + random_name_part() + std::string(running_suffix));
    return file.held() ? std::make_shared<Running>(std::move(file)) : nullptr;
}

} // namespace eawr::platform
