#include "eawr/platform/effect_attempts.hpp"

#include "eawr/core/sha256.hpp"
#include "exclusive_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <system_error>
#include <thread>
#include <utility>

namespace eawr::platform {
namespace {
namespace fs = std::filesystem;

constexpr std::size_t key_size = 64;
// The names of our files: a key, for a marker also "-" and random_name_part(), and the ending.
struct Form final { std::string_view ending; bool marker; };
constexpr Form trial_form{".trial", true}, failed_form{".failed", false};
constexpr Form old_marker_form{".running", true}; // discard_old() only
constexpr std::size_t token_size = 16;
constexpr std::size_t folder_entries = 8192; // one per effect that failed; more than that is not read
constexpr auto scan_wait = std::chrono::seconds(2);

fs::path path_of(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool is_hex(const std::string_view text, const std::size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool is_key(const std::string_view text) { return is_hex(text, key_size); }

// A file name of ours is plain ASCII; any other gives an empty text.
std::string ascii(const fs::path& name) {
    std::string text;
    for (const auto c : name.native()) {
        if (static_cast<std::uint32_t>(c) > 127U) return {};
        text.push_back(static_cast<char>(c));
    }
    return text;
}

// The key in a file name of exactly this form, otherwise an empty text.
std::string key_in(std::string_view name, const Form form) {
    if (!name.ends_with(form.ending)) return {};
    name.remove_suffix(form.ending.size());
    if (form.marker) {
        if (name.size() != key_size + 1 + token_size || name[key_size] != '-' || !is_hex(name.substr(key_size + 1), token_size)) return {};
        name.remove_suffix(1 + token_size);
    }
    return is_key(name) ? std::string(name) : std::string{};
}

ExclusiveFile take_turn(const std::string& path) {
    const auto until = std::chrono::steady_clock::now() + scan_wait;
    for (;;) {
        auto file = ExclusiveFile::open(path, true);
        if (file.state() != ExclusiveFile::State::busy || std::chrono::steady_clock::now() >= until) return file;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

struct Trial final {
    ExclusiveFile file;
    explicit Trial(ExclusiveFile held) : file(std::move(held)) {}
    ~Trial() { file.remove(); }
    Trial(const Trial&) = delete;
    Trial& operator=(const Trial&) = delete;
};

struct Found final {
    std::vector<std::string> names;
    bool complete{}; // the whole folder was read
};
// The files of ours in the folder that have one of these forms.
Found files_with(const std::string& folder, const std::initializer_list<Form> forms) {
    Found found;
    std::error_code error;
    std::size_t seen = 0;
    fs::directory_iterator at(path_of(folder), error);
    const fs::directory_iterator end;
    for (; !error && at != end && seen < folder_entries; at.increment(error), ++seen) {
        auto name = ascii(at->path().filename());
        const bool ours = std::any_of(forms.begin(), forms.end(), [&](const Form form) { return !key_in(name, form).empty(); });
        if (ours && plain_file(folder + "/" + name)) found.names.push_back(std::move(name));
    }
    found.complete = !error && at == end;
    return found;
}

// False when a file of ours is left, other than the marker of a window at work.
bool remove_files(const std::string& folder, const std::initializer_list<Form> forms) {
    const auto found = files_with(folder, forms);
    bool all = found.complete;
    for (const auto& name : found.names) {
        const auto path = folder + "/" + name;
        auto file = ExclusiveFile::open(path);
        if (file.state() == ExclusiveFile::State::busy && key_in(name, failed_form).empty()) continue;
        file.remove();
        all = !plain_file(path) && all;
    }
    return all;
}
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
    for (const auto& name : files_with(folder_, {failed_form, trial_form}).names) {
        if (auto key = key_in(name, failed_form); !key.empty()) {
            failed_.push_back(std::move(key));
            continue;
        }
        if (!turn.held()) continue;
        auto left = ExclusiveFile::open(folder_ + "/" + name);
        if (!left.held()) continue; // a window at work, or finished just now
        auto key = key_in(name, trial_form);
        const auto record = folder_ + "/" + key + std::string(failed_form.ending);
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
    static_cast<void>(ExclusiveFile::create(folder_ + "/" + std::string(key) + std::string(failed_form.ending)));
}

bool EffectAttempts::forget(const std::string& folder) {
    std::error_code error;
    if (fs::symlink_status(path_of(folder), error).type() == fs::file_type::not_found) return true;
    if (!plain_directory(folder)) return false;
    const auto turn = take_turn(folder + "/.scan");
    if (!turn.held()) return false;
    return remove_files(folder, {failed_form, trial_form});
}

void EffectAttempts::discard_old(const std::string& folder) {
    if (!plain_directory(folder)) return;
    {
        auto turn = ExclusiveFile::open(folder + "/.scan", true);
        if (!turn.held()) return;
        static_cast<void>(remove_files(folder, {failed_form, old_marker_form}));
        turn.remove();
    }
    std::error_code error;
    fs::remove(path_of(folder), error); // only when it is empty
}

std::shared_ptr<void> EffectAttempts::begin(const std::string_view key) const {
    if (!usable_ || !is_key(key) || !plain_directory(folder_)) return nullptr;
    // A name of its own for each piece of work, so two windows on one effect do not share a marker.
    auto file = ExclusiveFile::create(folder_ + "/" + std::string(key) + "-" + random_name_part() + std::string(trial_form.ending));
    return file.held() ? std::make_shared<Trial>(std::move(file)) : nullptr;
}

} // namespace eawr::platform
