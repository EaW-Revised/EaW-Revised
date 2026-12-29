#include "saved_games.hpp"

#include "galactic/save_dialog_model.hpp"

#include "eawr/platform/saved_games.hpp"
#include "eawr/checkpoint/checkpoint.hpp"

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <algorithm>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eawr::viewer {
namespace {

namespace fs = std::filesystem;
namespace ui = presentation::ui;

constexpr std::string_view save_extension = ".eawrsave";
constexpr std::string_view damaged_save_message = "The save file is damaged or is not a save.";
constexpr std::string_view auto_save_description = "[AutoSave]";
constexpr std::string_view quick_save_description = "[QuickSave]";
constexpr std::string_view auto_save_key = "TEXT_GUI_AUTO_SAVE";
constexpr std::string_view quick_save_key = "TEXT_GUI_QUICK_SAVE";

[[nodiscard]] fs::path slot_path(const fs::path& directory, std::string_view name) {
    return directory / (std::string(name) + std::string(save_extension));
}

#ifdef _WIN32
// The Win32 user-locale date and time (GetDateFormat and GetTimeFormat with no explicit format), as UTF-8.
[[nodiscard]] bool windows_timestamp(const CalendarTime& time, std::string& text) {
    SYSTEMTIME value{};
    value.wYear = static_cast<WORD>(time.year);
    value.wMonth = static_cast<WORD>(time.month);
    value.wDay = static_cast<WORD>(time.day);
    value.wHour = static_cast<WORD>(time.hour);
    value.wMinute = static_cast<WORD>(time.minute);
    value.wSecond = static_cast<WORD>(time.second);
    wchar_t date[128]{};
    wchar_t clock_text[128]{};
    if (GetDateFormatW(LOCALE_USER_DEFAULT, 0, &value, nullptr, date, 128) == 0
        || GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &value, nullptr, clock_text, 128) == 0) {
        return false;
    }
    const std::wstring wide = std::wstring(date) + L" - " + clock_text;
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) return false;
    text.resize(static_cast<std::size_t>(size));
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), size, nullptr, nullptr);
    return true;
}
#endif

} // namespace

SavedGameClock local_saved_game_clock() {
    SavedGameClock result;
    result.local = [](const std::int64_t seconds) {
        const auto time = static_cast<std::time_t>(seconds);
        std::tm value{};
#ifdef _WIN32
        localtime_s(&value, &time);
#else
        localtime_r(&time, &value);
#endif
        return CalendarTime{value.tm_year + 1900, value.tm_mon + 1, value.tm_mday, value.tm_hour, value.tm_min,
                            value.tm_sec};
    };
    result.format = [](const CalendarTime& time) {
        // WGS-155/161: the user-locale date, " - ", the user-locale time.
#ifdef _WIN32
        std::string localized;
        if (windows_timestamp(time, localized)) return localized;
#endif
        std::tm broken{};
        broken.tm_year = time.year - 1900;
        broken.tm_mon = time.month - 1;
        broken.tm_mday = time.day;
        broken.tm_hour = time.hour;
        broken.tm_min = time.minute;
        broken.tm_sec = time.second;
        std::ostringstream text;
        try {
            text.imbue(std::locale(""));
        } catch (const std::runtime_error&) {
            // An unavailable locale keeps the classic one.
        }
        text << std::put_time(&broken, "%x - %X");
        return text.str();
    };
    return result;
}

namespace {

[[nodiscard]] bool damaged_save(const core::Diagnostic& diagnostic) {
    return diagnostic.code == checkpoint::diagnostic_codes::malformed || diagnostic.code == checkpoint::diagnostic_codes::integrity
        || diagnostic.code == checkpoint::diagnostic_codes::section_order;
}

[[nodiscard]] bool content_differs(const core::Diagnostic& diagnostic) {
    return diagnostic.code == checkpoint::diagnostic_codes::other_build
        && diagnostic.message == "saved by another build: the content identity differs";
}

constexpr std::string_view unreadable_save_mods = "Mods: unavailable (the save file could not be read)";

// Neither the save nor the mounted mod carries a content checksum (Workshop mods without a finished check): nothing was lost
// that could have been compared, so the mod gets no line of its own.
[[nodiscard]] bool no_checksum_on_either_side(const mods::DescriptionFinding& finding, const mods::ModDescription& mounted) {
    return finding.kind == mods::FindingKind::checksum_unavailable && !finding.mod.checksum
        && std::any_of(mounted.entries.begin(), mounted.entries.end(), [&](const auto& entry) {
            return entry.kind == finding.mod.kind && entry.key == finding.mod.key && !entry.checksum; });
}

[[nodiscard]] std::string mod_finding_lines(const mods::ModDescription& saved, const mods::ModDescription& mounted,
    const InstalledModNames& installed) {
    std::string lines;
    for (auto finding : mods::compare_descriptions(saved, mounted)) {
        if (no_checksum_on_either_side(finding, mounted)) continue;
        if (!finding.mod.key.empty()) finding.mod.name = saved_game_mod_display_name(finding.mod, installed);
        lines += mods::describe_finding(finding) + '\n';
    }
    return lines;
}

} // namespace

std::vector<ui::LoadGameEntry> saved_game_entries(const std::span<const SavedGameFile> files,
                                                  const SavedGameClock& calendar) {
    struct Row {
        ui::LoadGameEntry entry;
        std::int64_t key{};
    };
    std::vector<Row> rows;
    const std::size_t count = std::min(files.size(), saved_game_list_limit);
    rows.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const SavedGameFile& file = files[index];
        // A file without a write time sorts as the epoch, as the in-game dialog does.
        const CalendarTime time = calendar.local(file.last_write_seconds.value_or(0));
        Row row;
        row.key = galactic::save_list_key(file.description, time.year, time.month, time.day, time.hour, time.minute,
                                          time.second);
        ui::LoadGameEntry& entry = row.entry;
        entry.kind = ui::EntryKind::saved_game;
        entry.file_name = file.name;
        entry.name = file.name;
        entry.modified_unix = file.last_write_seconds.value_or(0);
        if (file.description == auto_save_description) entry.label_key = std::string(auto_save_key);
        else if (file.description == quick_save_description) entry.label_key = std::string(quick_save_key);
        // The retail list shows the stored name; the reserved slots show a localized label instead,
        // and the description stands in when the text database has none.
        entry.text = entry.label_key.empty() ? file.name : file.description;
        if (file.last_write_seconds) entry.date_text = calendar.format(time);
        entry.playable = file.problem.empty();
        entry.problem = file.problem;
        entry.cheated = file.cheated;
        entry.this_pc_only = file.this_pc_only;
        rows.push_back(std::move(row));
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& left, const Row& right) { return left.key < right.key; });
    std::vector<ui::LoadGameEntry> entries;
    entries.reserve(rows.size());
    for (Row& row : rows) entries.push_back(std::move(row.entry));
    return entries;
}

bool autosave_listed(const fs::path& directory) {
    const auto encoded = directory.generic_u8string();
    const auto slot = platform::read_save_slot(std::string(encoded.begin(), encoded.end()), autosave_name);
    // WGS-161: a multiplayer host's autosave has the same name and is not in the single-player list.
    return slot && !slot.value().diagnostic && slot.value().campaign && !slot.value().campaign->multiplayer;
}

struct ProgressiveSaveList::State {
    struct Registry {
        std::mutex mutex;
        std::vector<std::pair<fs::path, std::weak_ptr<State>>> listings;
    };
    static Registry& registry() { static Registry value; return value; }
    struct Item {
        ProgressiveSaveRow row;
        fs::file_time_type modified{};
        std::uintmax_t size{};
        bool deleted{};
    };
    std::mutex mutex;
    std::vector<Item> items;
    std::string problem;
    std::string priority;
    std::uint64_t version{1};
    std::atomic<bool> cancelled{false};
};

ProgressiveSaveList::ProgressiveSaveList(fs::path directory, Reader reader) : state_(std::make_shared<State>()) {
    if (!reader) reader = platform::read_save_slot;
    auto state = state_;
    auto& registry = State::registry();
    // Register the snapshot atomically with deletion notifications, including its directory scan.
    const std::lock_guard registry_lock(registry.mutex);
    std::error_code error;
    if (directory.empty()) { state->problem = "the save directory is unavailable"; return; }
    if (!fs::exists(directory, error) && !error) return;
    fs::directory_iterator at(directory, error), end;
    if (error) { state->problem = "Cannot list saves: " + error.message(); return; }
    for (; at != end; at.increment(error)) {
        if (error) break;
        const auto path = at->path();
        const auto encoded = path.stem().generic_u8string();
        const std::string name(encoded.begin(), encoded.end());
        if (path.extension().string() != save_extension || !platform::valid_saved_game_name(name)) continue;
        State::Item item;
        item.row.slot.name = name;
        item.row.slot.description = name == autosave_name ? "[AutoSave]" : name == "Quick Save" ? "[QuickSave]" : name;
        item.modified = fs::last_write_time(path, error);
        if (!error) {
            const auto system_time = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                item.modified - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            item.row.slot.last_write_seconds = std::chrono::duration_cast<std::chrono::seconds>(system_time.time_since_epoch()).count();
        }
        error.clear(); item.size = fs::file_size(path, error);
        if (error) {
            core::Diagnostic diagnostic; diagnostic.message = "Cannot read save: " + error.message();
            item.row.slot.diagnostic = std::move(diagnostic); item.row.pending = false; error.clear();
        }
        state->items.push_back(std::move(item));
        if (state->items.size() > 1024) { state->items.clear(); state->problem = "Save list exceeds the 1024-slot limit."; return; }
    }
    if (error) { state->items.clear(); state->problem = "Cannot list saves: " + error.message(); return; }
    std::sort(state->items.begin(), state->items.end(), [](const auto& a, const auto& b) {
        return a.row.slot.name < b.row.slot.name;
    });
    std::error_code absolute_error;
    auto key = fs::absolute(directory, absolute_error).lexically_normal();
    if (absolute_error) key = directory.lexically_normal();
    std::erase_if(registry.listings, [](const auto& entry) { return entry.second.expired(); });
    registry.listings.emplace_back(std::move(key), state);
    const auto encoded = directory.generic_u8string();
    const std::string root(encoded.begin(), encoded.end());
    std::thread([state, directory = std::move(directory), root, reader = std::move(reader)] {
        for (;;) {
            std::size_t index{};
            std::string name;
            fs::file_time_type modified{};
            std::uintmax_t size{};
            {
                const std::lock_guard lock(state->mutex);
                if (state->cancelled) return;
                auto found = state->items.end();
                if (!state->priority.empty()) found = std::find_if(state->items.begin(), state->items.end(), [&](const auto& item) {
                    return !item.deleted && item.row.pending && item.row.slot.name == state->priority;
                });
                if (found == state->items.end()) {
                    for (auto it = state->items.begin(); it != state->items.end(); ++it)
                        if (!it->deleted && it->row.pending && (found == state->items.end() || it->modified > found->modified)) found = it;
                }
                if (found == state->items.end()) return;
                index = static_cast<std::size_t>(found - state->items.begin());
                name = found->row.slot.name; modified = found->modified; size = found->size;
            }
            auto result = reader(root, name);
            std::error_code check;
            const auto path = slot_path(directory, name);
            const auto after_time = fs::last_write_time(path, check);
            const bool changed_time = check || after_time != modified;
            check.clear(); const auto after_size = fs::file_size(path, check);
            const bool changed = changed_time || check || after_size != size;
            {
                const std::lock_guard lock(state->mutex);
                if (state->cancelled) return;
                auto& item = state->items[index];
                auto& row = item.row;
                if (changed) {
                    // This snapshot no longer describes the file at this path.
                    item.deleted = true;
                } else if (result) {
                    const auto listed_time = row.slot.last_write_seconds;
                    row.slot = std::move(result).value(); row.slot.last_write_seconds = listed_time;
                } else {
                    core::Diagnostic diagnostic;
                    diagnostic.message = result.error().message;
                    row.slot.diagnostic = std::move(diagnostic);
                }
                row.pending = false;
                ++state->version;
            }
        }
    }).detach();
}
ProgressiveSaveList::~ProgressiveSaveList() { cancel(); }
std::vector<ProgressiveSaveRow> ProgressiveSaveList::snapshot(std::uint64_t& version) const {
    const std::lock_guard lock(state_->mutex);
    version = state_->version;
    std::vector<ProgressiveSaveRow> rows; rows.reserve(state_->items.size());
    for (const auto& item : state_->items) if (!item.deleted) rows.push_back(item.row);
    return rows;
}
std::string ProgressiveSaveList::problem() const {
    const std::lock_guard lock(state_->mutex); return state_->problem;
}
std::uint64_t ProgressiveSaveList::version() const {
    const std::lock_guard lock(state_->mutex); return state_->version;
}
void ProgressiveSaveList::prioritize(std::string_view name) {
    const std::lock_guard lock(state_->mutex); state_->priority = std::string(name);
}
void ProgressiveSaveList::forget(std::string_view name) {
    const std::lock_guard lock(state_->mutex);
    for (auto& item : state_->items) if (item.row.slot.name == name) { item.deleted = true; ++state_->version; break; }
}
void ProgressiveSaveList::notify_deleted(const fs::path& directory, std::string_view name) {
    auto& registry = State::registry();
    const std::lock_guard registry_lock(registry.mutex);
    std::error_code error;
    auto key = fs::absolute(directory, error).lexically_normal();
    if (error) key = directory.lexically_normal();
    error.clear();
    const auto path = slot_path(directory, name);
    const auto modified = fs::last_write_time(path, error);
    bool present = !error;
    error.clear();
    const auto size = fs::file_size(path, error);
    present = present && !error;
    std::erase_if(registry.listings, [&](const auto& entry) {
        const auto state = entry.second.lock();
        if (!state) return true;
        if (entry.first == key) {
            const std::lock_guard lock(state->mutex);
            for (auto& item : state->items) {
                if (!item.deleted && item.row.slot.name == name
                    && (!present || item.modified != modified || item.size != size)) {
                    item.deleted = true; ++state->version; break;
                }
            }
        }
        return false;
    });
}
void ProgressiveSaveList::cancel() { state_->cancelled = true; }

ProgressiveDirectorySavedGameStore::ProgressiveDirectorySavedGameStore(fs::path directory, SavedGameClock calendar,
    const SavedGameFilter filter, ProgressiveSaveList::Reader reader)
    : directory_(std::move(directory)), calendar_(std::move(calendar)), filter_(filter), reader_(directory_, std::move(reader)) {}
ui::SavedGameListing ProgressiveDirectorySavedGameStore::list() const {
    ui::SavedGameListing listing;
    listing.problem = reader_.problem();
    const auto rows = reader_.snapshot(version_);
    std::vector<SavedGameFile> files;
    const auto count = std::min(rows.size(), saved_game_list_limit);
    files.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& row = rows[i]; const auto& slot = row.slot;
        if (!row.pending && slot.skirmish && filter_ == SavedGameFilter::multiplayer) continue;
        if (!row.pending && slot.campaign && filter_ != SavedGameFilter::all
            && slot.campaign->multiplayer != (filter_ == SavedGameFilter::multiplayer)) continue;
        SavedGameFile file;
        file.name = slot.name; file.description = slot.description; file.last_write_seconds = slot.last_write_seconds;
        file.cheated = slot.cheated;
        file.this_pc_only = slot.campaign && slot.campaign->this_pc_only;
        if (row.pending) file.problem = ui::reading_metadata_problem;
        else if (slot.diagnostic) file.problem = slot.diagnostic->message;
        else if (filter_ != SavedGameFilter::all && !slot.campaign && !slot.skirmish) file.problem = "This save records no campaign.";
        files.push_back(std::move(file));
    }
    listing.entries = saved_game_entries(files, calendar_);
    return listing;
}
bool ProgressiveDirectorySavedGameStore::poll() {
    return reader_.version() != version_;
}
void ProgressiveDirectorySavedGameStore::prioritize(std::string_view name) { reader_.prioritize(name); }
void ProgressiveDirectorySavedGameStore::cancel() { reader_.cancel(); }
ui::DeleteResult ProgressiveDirectorySavedGameStore::erase(std::string_view name) {
    DirectorySavedGameStore source(directory_, calendar_, filter_);
    const auto result = source.erase(name);
    if (result == ui::DeleteResult::deleted || result == ui::DeleteResult::missing)
        ProgressiveSaveList::notify_deleted(directory_, name);
    return result;
}

DirectorySavedGameStore::DirectorySavedGameStore(fs::path directory, SavedGameClock calendar, const bool require_campaign)
    : DirectorySavedGameStore(std::move(directory), std::move(calendar),
                              require_campaign ? SavedGameFilter::single_player : SavedGameFilter::all) {}

DirectorySavedGameStore::DirectorySavedGameStore(fs::path directory, SavedGameClock calendar, const SavedGameFilter filter)
    : directory_(std::move(directory)), calendar_(std::move(calendar)), filter_(filter) {}

std::vector<SavedGameFile> DirectorySavedGameStore::files(std::string& problem) const {
    std::vector<SavedGameFile> files;
    problem.clear();
    if (directory_.empty()) {
        problem = "the save directory is unavailable";
        return files;
    }
    const auto slots = platform::list_saved_games(directory_);
    if (!slots) {
        problem = slots.error().message;
        return files;
    }
    // WGS-161 scans repository indices 0..99 before skipping multiplayer slots.
    const std::size_t count = std::min(slots.value().size(), saved_game_list_limit);
    files.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const platform::LiveSaveSlot& slot = slots.value()[index];
        if (slot.skirmish && filter_ == SavedGameFilter::multiplayer) continue;
        // WGS-161: multiplayer saves are not in the single-player Load list.
        if (slot.campaign && filter_ != SavedGameFilter::all
            && slot.campaign->multiplayer != (filter_ == SavedGameFilter::multiplayer)) continue;
        SavedGameFile file;
        file.name = slot.name;
        file.description = slot.description;
        file.last_write_seconds = slot.last_write_seconds;
        file.completed_tick = slot.completed_tick;
        file.galactic_frame = slot.galactic_frame;
        file.bytes = slot.bytes;
        file.child = slot.child;
        file.skirmish = slot.skirmish;
        file.cheated = slot.cheated;
        file.this_pc_only = slot.campaign && slot.campaign->this_pc_only;
        if (slot.diagnostic) file.problem = slot.diagnostic->message;
        else if (filter_ != SavedGameFilter::all && !slot.campaign && !slot.skirmish) file.problem = "This save records no campaign.";
        files.push_back(std::move(file));
    }
    return files;
}

ui::SavedGameListing DirectorySavedGameStore::list() const {
    ui::SavedGameListing listing;
    const std::vector<SavedGameFile> found = files(listing.problem);
    listing.entries = saved_game_entries(found, calendar_);
    return listing;
}

ui::DeleteResult DirectorySavedGameStore::erase(const std::string_view name) {
    if (directory_.empty() || !platform::valid_saved_game_name(name)) return ui::DeleteResult::outside_store;
    const fs::path target = slot_path(directory_, name);
    std::error_code error;
    if (fs::is_symlink(fs::symlink_status(target, error))) return ui::DeleteResult::outside_store;
    error.clear();
    if (!fs::is_regular_file(target, error)) return ui::DeleteResult::missing;
    return platform::delete_saved_game(directory_, name) ? ui::DeleteResult::deleted : ui::DeleteResult::failed;
}

ui::SavedGameListing checked_saved_game_listing(const DirectorySavedGameStore& source,
    const std::function<std::string(const checkpoint::Checkpoint&)>& admission,
    const std::function<void(std::string_view, const checkpoint::Checkpoint&)>& observe) {
    auto listing = source.list();
    const auto directory = source.directory().generic_u8string();
    for (auto& row : listing.entries) if (row.playable) {
        auto bytes = platform::read_saved_game_bytes(std::string(directory.begin(), directory.end()), row.file_name);
        const auto saved = bytes ? checkpoint::parse_checkpoint(bytes.value())
                                 : core::Result<checkpoint::Checkpoint>::failure(bytes.error());
        if (saved && observe) observe(row.file_name, saved.value());
        row.problem = saved ? admission(saved.value()) : saved.error().message;
        row.playable = row.problem.empty();
    }
    return listing;
}

std::optional<mods::ModDescription> saved_game_mod_description(std::span<const std::uint8_t> bytes) {
    const auto saved = checkpoint::parse_checkpoint(bytes);
    return saved ? saved_game_mod_description(saved.value()) : std::nullopt;
}

std::optional<mods::ModDescription> saved_game_mod_description(const checkpoint::Checkpoint& saved) {
    const auto* section = saved.find(checkpoint::SectionId::mod_list);
    // Version 1 is the mod-description section this viewer understands.
    if (!section || section->version != 1) return {};
    return mods::decode_description(section->bytes);
}

struct SavedGameModBlock::State {
    struct Entry {
        std::string unavailable; // the block's text when the save cannot be read; empty otherwise
        bool galaxy{};
        bool recorded{};
        bool stat_valid{};
        fs::file_time_type modified{};
        std::uintmax_t size{};
        std::optional<mods::ModDescription> description;
        mods::ModDescription mounted;
        std::string text;
        bool has_text{};
    };
    struct Request {
        std::string name;
        mods::ModDescription mounted;
        InstalledModNames installed;
    };
    std::mutex mutex;
    std::condition_variable changed;
    std::map<std::string, Entry> entries;
    std::optional<Request> requested;
    bool cancelled{};
};
SavedGameModBlock::SavedGameModBlock(std::filesystem::path directory) : state_(std::make_shared<State>()) {
    auto state = state_;
    const auto encoded = directory.generic_u8string();
    const std::string root(encoded.begin(), encoded.end());
    std::thread([state, root, directory = std::move(directory)] {
        for (;;) {
            State::Request request;
            State::Entry entry;
            bool cached{};
            {
                std::unique_lock lock(state->mutex);
                state->changed.wait(lock, [&] { return state->cancelled || state->requested.has_value(); });
                if (state->cancelled) return;
                request = std::move(*state->requested); state->requested.reset();
                const auto found = state->entries.find(request.name);
                if (found != state->entries.end()) { entry = found->second; cached = true; }
            }
            const auto path = slot_path(directory, request.name);
            std::error_code error;
            const auto modified = fs::last_write_time(path, error);
            bool stat_valid = !error;
            error.clear(); const auto size = fs::file_size(path, error);
            stat_valid = stat_valid && !error;
            if (!cached || !stat_valid || !entry.stat_valid || entry.modified != modified || entry.size != size) {
                entry = State::Entry{};
                entry.modified = modified; entry.size = size; entry.stat_valid = stat_valid;
                entry.unavailable = unreadable_save_mods;
                if (stat_valid) {
                    auto bytes = platform::read_saved_game_bytes(root, request.name);
                    if (bytes) {
                        const auto parsed = checkpoint::parse_checkpoint(bytes.value());
                        if (!parsed) entry.unavailable = damaged_save(parsed.error())
                            ? "Mods: unavailable (the save is damaged)" : "Mods: unavailable (this version cannot read the save)";
                        else {
                            entry.unavailable.clear();
                            entry.galaxy = (parsed.value().header.flags & checkpoint::flag_galaxy) != 0;
                            if (const auto* section = parsed.value().find(checkpoint::SectionId::mod_list)) {
                                entry.recorded = true;
                                if (section->version == 1) entry.description = mods::decode_description(section->bytes);
                            }
                        }
                    }
                    error.clear(); const auto after_time = fs::last_write_time(path, error);
                    const bool time_changed = error || after_time != modified;
                    error.clear(); const auto after_size = fs::file_size(path, error);
                    if (time_changed || error || after_size != size) {
                        entry.unavailable = "Mods: unavailable (the save changed while it was read)"; entry.stat_valid = false;
                    }
                }
            }
            entry.mounted = request.mounted;
            // A skirmish battle save has no mod list by design and shows no block; a campaign save should have one.
            entry.text = !entry.unavailable.empty() ? entry.unavailable
                : !entry.recorded ? std::string(entry.galaxy ? "Mods: no mod list recorded" : "")
                : saved_game_mod_details(entry.description, request.mounted, request.installed);
            entry.has_text = true;
            {
                const std::lock_guard lock(state->mutex);
                if (state->cancelled) return;
                state->entries.insert_or_assign(request.name, std::move(entry));
            }
        }
    }).detach();
}
SavedGameModBlock::~SavedGameModBlock() {
    { const std::lock_guard lock(state_->mutex); state_->cancelled = true; }
    state_->changed.notify_one();
}
std::string SavedGameModBlock::text(const std::string_view name, const mods::ModDescription& mounted,
    const InstalledModNames& installed) const {
    if (!platform::valid_saved_game_name(name)) return std::string(unreadable_save_mods);
    const std::lock_guard lock(state_->mutex);
    const auto found = state_->entries.find(std::string(name));
    const bool ready = found != state_->entries.end() && found->second.has_text && found->second.mounted == mounted;
    const std::string result = ready ? found->second.text : "Mods: reading saved games";
    // Refresh on request so names discovered after the first read can replace placeholders.
    state_->requested = State::Request{std::string(name), mounted, installed};
    state_->changed.notify_one();
    return result;
}

std::string saved_game_mod_display_name(const mods::DescriptionEntry& entry, const InstalledModNames& installed) {
    const auto known = installed && !entry.key.empty() ? installed(entry.key) : std::string{};
    const std::string bare_id = entry.key.rfind("workshop:", 0) == 0 ? entry.key.substr(9) : entry.key;
    // "Name [id]" for a named Workshop mod; the id alone when only the id is known.
    if (!known.empty()) return known == bare_id || bare_id == entry.key ? known : known + " [" + bare_id + "]";
    const bool generic = entry.name.empty() || entry.name.rfind("Workshop item ", 0) == 0;
    return !generic ? entry.name : !bare_id.empty() ? bare_id : std::string("Unknown mod");
}

core::Result<std::string> saved_game_mod_prompt(const ui::SavedGameRequest& request, const mods::ModDescription& mounted,
    const InstalledModNames& installed) {
    using Result = core::Result<std::string>;
    const auto directory = request.directory.generic_u8string();
    auto bytes = platform::read_saved_game_bytes(std::string(directory.begin(), directory.end()), request.name);
    if (!bytes) return Result::failure(bytes.error());
    auto saved = checkpoint::parse_checkpoint(bytes.value());
    if (!saved) {
        auto error = saved.error();
        if (damaged_save(error)) error.message = std::string(damaged_save_message) + " " + error.message;
        return Result::failure(std::move(error));
    }
    // #10814: a save of another version is refused as that here, not after a mod confirmation and a campaign start.
    if ((saved.value().header.flags & checkpoint::flag_galaxy) != 0)
        if (auto version = checkpoint::check_galaxy_save_version(saved.value()); !version) return Result::failure(version.error());
    // Tactical saves use their own load path, which checks the content itself; their mod list is only shown.
    if (saved.value().find(checkpoint::SectionId::tactical_host)) return Result::success({});
    const auto* section = saved.value().find(checkpoint::SectionId::mod_list);
    auto description = section && section->required && section->version == 1 ? mods::decode_description(section->bytes) : std::nullopt;
    if (!description) {
        core::Diagnostic error; error.code = "EAWR-CKP-0116"; error.message = "The saved mod description is missing, malformed or unsupported.";
        return Result::failure(std::move(error));
    }
    if (!mods::description_needs_confirmation(*description, mounted)) return Result::success({});
    std::string prompt = "This save used different mods or mod content.\n";
    prompt += mod_finding_lines(*description, mounted, installed);
    prompt += "Load with your current mods?";
    return Result::success(std::move(prompt));
}

std::string saved_game_refusal_mods(const core::Diagnostic& diagnostic, const ui::SavedGameRequest& request,
    const mods::ModDescription& mounted, const InstalledModNames& installed) {
    if (!content_differs(diagnostic)) return {};
    const auto directory = request.directory.generic_u8string();
    const auto bytes = platform::read_saved_game_bytes(std::string(directory.begin(), directory.end()), request.name);
    if (!bytes) return {};
    const auto description = saved_game_mod_description(bytes.value());
    if (!description || !mods::description_needs_confirmation(*description, mounted)) return {};
    return "\nThis save used different mods or mod content:\n" + mod_finding_lines(*description, mounted, installed);
}

std::string saved_game_restore_refusal(const core::Diagnostic& diagnostic, const SavedGameRestoreStage stage) {
    constexpr std::string_view message = "The saved game could not be restored with the current content. Check its mods.\n";
    const auto text = core::format_diagnostic(diagnostic);
    // #8648: a save the build identities show to come from another version of the game says so instead of blaming its mods.
    if (diagnostic.source_id) {
        const auto version_text = [&](const std::string_view kind) {
            return "This save was made by " + std::string(kind) + " version of EAWR and cannot be loaded by this version.\n" + text;
        };
        if (*diagnostic.source_id == checkpoint::source_older_build) return version_text("an older");
        if (*diagnostic.source_id == checkpoint::source_newer_build) return version_text("a newer");
        if (*diagnostic.source_id == checkpoint::source_other_version) return version_text("a different");
    }
    if (damaged_save(diagnostic)) return std::string(damaged_save_message) + "\n" + text;
    const bool content = content_differs(diagnostic);
    const bool restore = stage == SavedGameRestoreStage::reconstruction
        || diagnostic.code == checkpoint::diagnostic_codes::restore_failed || diagnostic.code == checkpoint::diagnostic_codes::inconsistent;
    const bool start_content = stage == SavedGameRestoreStage::owner_start && diagnostic.code == "EAWR-SIM-0501";
    // #10814: the data differs from the save's; the build is the running one, or it would have been named above.
    if (content) return "The game data (mods or game files) differs from the data this save was made with. Check its mods.\n" + text;
    return restore || start_content ? std::string(message) + text : text;
}

std::string saved_game_mod_details(std::span<const std::uint8_t> bytes, const mods::ModDescription& mounted,
    const InstalledModNames& installed) {
    return saved_game_mod_details(saved_game_mod_description(bytes), mounted, installed);
}

// One row per saved mod: its name (installed-mod data first, then the name the save carries, the id only as a last
// resort) and whether it is installed, installed but not mounted, missing, or a different version.
std::string saved_game_mod_details(const std::optional<mods::ModDescription>& description, const mods::ModDescription& mounted,
    const InstalledModNames& installed) {
    if (!description) return "Mods: unavailable (the save's mod list could not be read)";
    const auto findings = mods::compare_descriptions(*description, mounted);
    const auto generic = [](const std::string& name) { return name.empty() || name.rfind("Workshop item ", 0) == 0; };
    const auto installed_name = [&](const mods::DescriptionEntry& entry) {
        return installed && !entry.key.empty() ? installed(entry.key) : std::string{};
    };
    // The display name of a saved mod: installed-mod data first (modinfo name, then any name source the caller adds to
    // `installed`), then the name the save carries, the bare id only as a last resort.
    const auto display_name = [&](const mods::DescriptionEntry& entry) { return saved_game_mod_display_name(entry, installed); };
    std::string text = "Mods:";
    if (description->entries.empty()) text += description->complete ? " None" : " Unknown";
    for (const auto& entry : description->entries) {
        const auto known = installed_name(entry);
        const bool missing = std::any_of(findings.begin(), findings.end(), [&](const auto& f) {
            return f.kind == mods::FindingKind::missing && f.mod.key == entry.key && f.mod.name == entry.name; });
        const bool different = std::any_of(findings.begin(), findings.end(), [&](const auto& f) {
            return (f.kind == mods::FindingKind::version_changed || f.kind == mods::FindingKind::content_changed)
                && f.mod.key == entry.key; });
        // Mounted and identified is the only "installed" claim; with the mounted list still incomplete, an unmatched row is unchecked.
        const bool mounted_here = !entry.key.empty() && std::any_of(mounted.entries.begin(), mounted.entries.end(), [&](const auto& m) {
            return m.kind == entry.kind && m.key == entry.key; });
        const bool unchecked_row = !missing && !different && !mounted_here;
        std::string name = display_name(entry);
        if (known.empty() && missing && generic(entry.name)) name = "Mod not installed: " + name;
        text += "\n- " + name + (missing ? (known.empty() ? " (missing)" : " (installed, not enabled)")
            : different ? " (different version)" : unchecked_row ? " (not checked yet)" : " (installed)");
    }
    if (mods::description_needs_confirmation(*description, mounted)) return text + "\nDifferent from mounted mods";
    if (findings.empty()) return text + "\nMatches mounted mods";
    // Advisory findings only: say plainly what could not be compared.
    std::string unchecked;
    for (const auto& finding : findings) {
        if (no_checksum_on_either_side(finding, mounted)) continue;
        // The line names the mod the way its row does, never by its Workshop id when a name is known.
        auto line = finding;
        if (!line.mod.key.empty()) line.mod.name = display_name(line.mod);
        unchecked += "\n" + mods::describe_finding(line);
    }
    return text + (unchecked.empty() ? std::string("\nMatches mounted mods (content not compared)") : "\nNot fully checked:" + unchecked);
}

ui::DeleteResult SnapshotSavedGameStore::erase(const std::string_view name) {
    const auto result = source_->erase(name);
    if (result == ui::DeleteResult::deleted || result == ui::DeleteResult::missing)
        std::erase_if(listing_.entries, [&](const auto& row) { return row.file_name == name; });
    return result;
}

} // namespace eawr::viewer
