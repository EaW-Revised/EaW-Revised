#include "save_repository.hpp"
#include "live_save_transport.hpp"
#include "eawr/checkpoint/save_file.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/publish_files.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <mutex>

namespace eawr::platform::save_detail {
namespace {
namespace fs = std::filesystem;

// All repository entry points share this lock, including session-free menu calls.
// Helpers suffixed _unlocked run only while an entry point holds it. No session
// locks or user callbacks are acquired or invoked within the repository.
std::mutex repository_mutex;

[[nodiscard]] fs::path native_path(const std::string_view value) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(value.data()), value.size()));
}
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic error; error.code = "EAWR-SAVE-0101"; error.message = std::move(message);
    return core::Result<T>::failure(std::move(error));
}
fs::path slot_path(const std::string& directory, std::string_view name) {
    return native_path(directory) / (std::string(name) + ".eawrsave");
}
template<class FileClock = fs::file_time_type::clock>
auto system_file_time(fs::file_time_type modified) {
    // GCC's file clock supplies to_sys; MSVC supplies to_utc instead. Avoid
    // clock_cast, which is absent in older supported standard libraries.
    if constexpr (requires { FileClock::to_sys(modified); }) return FileClock::to_sys(modified);
    else {
        const auto file_now = FileClock::now();
        const auto system_now = std::chrono::system_clock::now();
        return system_now + std::chrono::duration_cast<std::chrono::system_clock::duration>(modified - file_now);
    }
}
}
std::filesystem::path slot_file(const std::string& directory, std::string_view name) {
    return slot_path(directory, name);
}
bool valid_name(std::string_view name) noexcept {
    return !name.empty() && name.size() <= 64 && name.front() != ' ' && name.back() != ' '
        && std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_';
        });
}
core::Result<void> write(const std::string& directory, std::string_view name,
    std::span<const std::uint8_t> bytes, bool overwrite) {
    const std::lock_guard lock(repository_mutex);
    if (directory.empty() || !valid_name(name)) return fail<void>("Choose a valid save name and directory.");
    std::error_code error; fs::create_directories(native_path(directory), error);
    if (error) return fail<void>("Cannot create save directory: " + error.message());
    const auto target = slot_path(directory, name);
    if (fs::is_symlink(fs::symlink_status(target, error))) return fail<void>("Save slot is a symbolic link.");
    error.clear();
    if (!overwrite && fs::exists(target, error)) return fail<void>("Save already exists; confirm overwrite.");
    if (error) return fail<void>("Cannot inspect save slot: " + error.message());
    const auto report = publish_path_files({{"save", target, std::string(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()), true}});
    if (report.failure) return fail<void>(report.failure->message);
    return core::Result<void>::success();
}
namespace {
core::Result<std::vector<std::uint8_t>> read_file_unlocked(const std::string& directory, std::string_view name) {
    using Bytes = std::vector<std::uint8_t>;
    if (directory.empty() || !valid_name(name)) return fail<Bytes>("Invalid save name or directory.");
    const auto target = slot_path(directory, name);
    std::error_code error;
    if (fs::is_symlink(fs::symlink_status(target, error))) return fail<Bytes>("Save slot is a symbolic link.");
    error.clear(); const auto size = fs::file_size(target, error);
    if (error) return fail<Bytes>("Cannot read save: " + error.message());
    if (size > checkpoint::max_bytes) return fail<Bytes>("Save exceeds the checkpoint byte limit.");
    Bytes bytes(static_cast<std::size_t>(size)); std::ifstream input(target, std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
        return fail<Bytes>("Could not read the complete save.");
    // Refuse a file that grew between size and read as well as a short read.
    if (input.peek() != std::char_traits<char>::eof()) return fail<Bytes>("Save changed while reading.");
    return core::Result<Bytes>::success(std::move(bytes));
}
core::Result<std::vector<std::uint8_t>> read_unlocked(const std::string& directory, std::string_view name) {
    auto bytes = read_file_unlocked(directory, name);
    if (bytes && checkpoint::compressed_save_file(bytes.value())) return checkpoint::expand_save_file(bytes.value(), name);
    return bytes;
}
LiveSaveSlot describe_unlocked(const std::string& directory, std::string_view name) {
    LiveSaveSlot slot; slot.name = std::string(name);
    slot.description = slot.name == "Quick Save" ? "[QuickSave]"
        : slot.name == "Auto Save" ? "[AutoSave]" : slot.name;
    std::error_code error;
    const auto modified = fs::last_write_time(slot_path(directory, name), error);
    if (!error) slot.last_write_seconds = std::chrono::duration_cast<std::chrono::seconds>(
        system_file_time(modified).time_since_epoch()).count();
    auto bytes = read_unlocked(directory, slot.name);
    if (!bytes) { slot.diagnostic = bytes.error(); return slot; }
    slot.bytes = bytes.value().size(); auto parsed = checkpoint::parse_checkpoint(bytes.value());
    if (!parsed) { slot.diagnostic = parsed.error(); return slot; }
    slot.completed_tick = parsed.value().header.completed_tick;
    slot.galactic_frame = parsed.value().header.galactic_frame;
    slot.seed = parsed.value().header.seed;
    slot.child = (parsed.value().header.flags & checkpoint::flag_child) != 0;
    // DC-3 #8377 / DC-4 #8372: either debug section marks the save (galaxy latch or battle-debug), written once.
    slot.cheated = parsed.value().find(checkpoint::SectionId::debug_console) != nullptr
        || parsed.value().find(checkpoint::SectionId::battle_debug) != nullptr;
    // A skirmish battle save records no campaign; it is listed as what it is, not as a broken campaign.
    if ((parsed.value().header.flags & checkpoint::flag_galaxy) == 0 && slot.child
        && parsed.value().find(checkpoint::SectionId::tactical_host) != nullptr) {
        slot.skirmish = true;
        return slot;
    }
    auto campaign = decode_campaign(parsed.value());
    if (!campaign) slot.diagnostic = campaign.error();
    else slot.campaign = std::move(campaign).value();
    // DC-7 #8374: a multiplayer game whose host allowed cheats is marked from its start. Its setup says so; only a multiplayer
    // save is opened that far. A setup this build cannot read changes nothing here: the load itself refuses such a save.
    if (slot.campaign) {
        if (const auto setup = checkpoint::inspect_game_setup(parsed.value())) {
            slot.auto_resolve_selection = setup.value().auto_resolve_selection;
            slot.space_fleet_grouping = setup.value().space_fleet_grouping;
            if (!slot.cheated && slot.campaign->multiplayer) slot.cheated = host_allowed_cheats(setup.value());
        }
    }
    return slot;
}
} // namespace
core::Result<std::vector<std::uint8_t>> read(const std::string& directory, std::string_view name) {
    const std::lock_guard lock(repository_mutex);
    return read_unlocked(directory, name);
}
LiveSaveSlot describe(const std::string& directory, std::string_view name) {
    const std::lock_guard lock(repository_mutex);
    return describe_unlocked(directory, name);
}
namespace {
core::Result<std::vector<std::string>> names_unlocked(const std::string& directory) {
    using Names = std::vector<std::string>;
    if (directory.empty()) return fail<Names>("Save directory is unavailable.");
    std::error_code error;
    if (!fs::exists(native_path(directory), error) && !error) return core::Result<Names>::success({});
    fs::directory_iterator at(native_path(directory), error), end;
    if (error) return fail<Names>("Cannot list saves: " + error.message());
    Names names;
    for (; at != end; at.increment(error)) {
        if (error) return fail<Names>("Cannot list saves: " + error.message());
        const auto path = at->path();
        const auto encoded_name = path.stem().generic_u8string();
        std::string name(encoded_name.begin(), encoded_name.end());
        if (path.extension() != ".eawrsave" || !valid_name(name)) continue;
        names.push_back(std::move(name));
        if (names.size() > 1024) return fail<Names>("Save list exceeds the 1024-slot limit.");
    }
    if (error) return fail<Names>("Cannot list saves: " + error.message());
    std::sort(names.begin(), names.end());
    return core::Result<Names>::success(std::move(names));
}
} // namespace
core::Result<std::vector<std::string>> list_names(const std::string& directory) {
    const std::lock_guard lock(repository_mutex);
    return names_unlocked(directory);
}
core::Result<std::vector<LiveSaveSlot>> list(const std::string& directory) {
    const std::lock_guard lock(repository_mutex);
    using Slots = std::vector<LiveSaveSlot>;
    const auto names = names_unlocked(directory);
    if (!names) return core::Result<Slots>::failure(names.error());
    Slots slots;
    slots.reserve(names.value().size());
    for (const auto& name : names.value()) slots.push_back(describe_unlocked(directory, name));
    return core::Result<Slots>::success(std::move(slots));
}
core::Result<void> erase(const std::string& directory, std::string_view name) {
    const std::lock_guard lock(repository_mutex);
    if (directory.empty() || !valid_name(name)) return fail<void>("Invalid save name or directory.");
    std::error_code error; const auto target = slot_path(directory, name);
    if (fs::is_symlink(fs::symlink_status(target, error))) return fail<void>("Save slot is a symbolic link.");
    error.clear(); const bool removed = fs::remove(target, error);
    if (error || !removed) return fail<void>("Could not delete the save" + (error ? ": " + error.message() : "."));
    return core::Result<void>::success();
}
} // namespace eawr::platform::save_detail

namespace eawr::platform {
core::Result<std::vector<std::uint8_t>> read_saved_game_file(std::string_view directory, std::string_view name) {
    const std::lock_guard lock(save_detail::repository_mutex);
    return save_detail::read_file_unlocked(std::string(directory), name);
}
core::Result<std::vector<std::uint8_t>> read_saved_game_bytes(std::string_view directory, std::string_view name) {
    return save_detail::read(std::string(directory), name);
}
core::Result<LiveSaveSlot> read_save_slot(std::string_view directory, std::string_view name) {
    const std::lock_guard lock(save_detail::repository_mutex);
    const std::string root(directory);
    if (root.empty() || !save_detail::valid_name(name)) {
        core::Diagnostic error; error.code = "EAWR-SAVE-0101"; error.message = "Invalid save name or directory.";
        return core::Result<LiveSaveSlot>::failure(std::move(error));
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(save_detail::slot_file(root, name), error)) {
        core::Diagnostic missing; missing.code = "EAWR-SAVE-0101"; missing.message = "Save not found: " + std::string(name);
        return core::Result<LiveSaveSlot>::failure(std::move(missing));
    }
    return core::Result<LiveSaveSlot>::success(save_detail::describe_unlocked(root, name));
}
} // namespace eawr::platform
