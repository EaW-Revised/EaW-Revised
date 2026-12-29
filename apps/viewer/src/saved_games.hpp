#pragma once

// The Load Game screen's saved-game list (MNU-39, WGS-155/156/161): the save files of the save
// directory as rows of the retail list, in the retail order, behind the engine-free
// ui::SavedGameStore seam. It reuses the order key of the in-campaign dialog (galactic/
// save_dialog_model.hpp), so the front end and the in-game Load dialog list a directory the same way.
//
// The directory store lists and deletes through the platform's session-free wrapper over the save
// repository (eawr/platform/saved_games.hpp): the front end has no running session, and the session's
// save_slots() and delete_save() need one. Campaign identity admits single-player authored saves;
// synthetic gallery fixtures explicitly opt out. Rows retain the retail name and timestamp columns.

#include "eawr/presentation/ui/load_game.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/core/result.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <functional>
#include <optional>
#include <memory>
#include <map>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::checkpoint { struct Checkpoint; }

namespace eawr::viewer {

// A local calendar time, as the retail sort key and date column take it.
struct CalendarTime final {
    int year{}, month{}, day{}, hour{}, minute{}, second{};
};

// What the list reads from one save file.
struct SavedGameFile final {
    std::string name;        // the stored save name: the file name without its extension
    std::string description; // the stored description; "[AutoSave]" / "[QuickSave]" for reserved slots
    std::optional<std::int64_t> last_write_seconds; // unix seconds
    std::uint64_t completed_tick{}, galactic_frame{}, bytes{};
    bool child{};            // saved during a tactical battle
    bool skirmish{};         // #3989: a skirmish battle save
    bool cheated{};          // DC-4 #8372 / DC-3 #8377: the save used debug commands, or its multiplayer host allowed them (DC-7 #8374)
    bool this_pc_only{};     // #8876: a multiplayer save the other players did not agree to
    std::string problem;     // why the file cannot be read; empty when it parses
};

// The clock the date column and the order key use: unix seconds to local calendar time, and the
// date column's text for it. Tests inject fixed ones.
struct SavedGameClock final {
    std::function<CalendarTime(std::int64_t)> local;
    std::function<std::string(const CalendarTime&)> format;
};
// The machine's local time zone, and the user-locale date and time as the retail list shows them.
[[nodiscard]] SavedGameClock local_saved_game_clock();

// The retail load list scans the first 100 slots of the repository (WGS-161).
inline constexpr std::size_t saved_game_list_limit = 100;

// FES-05: the stored name of the autosave slot, and whether the single-player list has it as a readable save. Reads that one
// file, not the directory.
inline constexpr std::string_view autosave_name = "Auto Save";
[[nodiscard]] bool autosave_listed(const std::filesystem::path& directory);

enum class SavedGameFilter { single_player, multiplayer, all };

// The rows for these files, in file order, as the retail list shows them: reserved slots keep
// their TEXT key, then ascending WGS-156 key, equal keys in file order. Only the first
// saved_game_list_limit files are listed.
[[nodiscard]] std::vector<presentation::ui::LoadGameEntry> saved_game_entries(
    std::span<const SavedGameFile> files, const SavedGameClock& calendar);

// The save directory as a SavedGameStore.
class DirectorySavedGameStore final : public presentation::ui::SavedGameStore {
public:
    explicit DirectorySavedGameStore(std::filesystem::path directory,
                                     SavedGameClock calendar = local_saved_game_clock(),
                                     bool require_campaign = true);
    DirectorySavedGameStore(std::filesystem::path directory, SavedGameClock calendar, SavedGameFilter filter);

    [[nodiscard]] presentation::ui::SavedGameListing list() const override;
    [[nodiscard]] presentation::ui::DeleteResult erase(std::string_view name) override;
    [[nodiscard]] std::filesystem::path directory() const override { return directory_; }

    // The files of the directory in name order, unparsed rows included; a missing directory lists none.
    [[nodiscard]] std::vector<SavedGameFile> files(std::string& problem) const;

private:
    std::filesystem::path directory_;
    SavedGameClock calendar_;
    SavedGameFilter filter_;
};

// Directory facts are available before the background checkpoint reader finishes. The worker
// owns only its copied path and shared state; cancelling never waits for a file already in flight.
struct ProgressiveSaveRow final {
    platform::LiveSaveSlot slot;
    bool pending{true};
};
class ProgressiveSaveList final {
public:
    using Reader = std::function<core::Result<platform::LiveSaveSlot>(std::string_view, std::string_view)>;
    explicit ProgressiveSaveList(std::filesystem::path directory, Reader reader = {});
    ~ProgressiveSaveList();
    ProgressiveSaveList(const ProgressiveSaveList&) = delete;
    ProgressiveSaveList& operator=(const ProgressiveSaveList&) = delete;
    [[nodiscard]] std::vector<ProgressiveSaveRow> snapshot(std::uint64_t& version) const;
    [[nodiscard]] std::string problem() const;
    [[nodiscard]] std::uint64_t version() const;
    void prioritize(std::string_view name);
    void forget(std::string_view name);
    static void notify_deleted(const std::filesystem::path& directory, std::string_view name);
    void cancel();
private:
    struct State;
    std::shared_ptr<State> state_;
};

class ProgressiveDirectorySavedGameStore final : public presentation::ui::SavedGameStore {
public:
    explicit ProgressiveDirectorySavedGameStore(std::filesystem::path directory,
        SavedGameClock calendar = local_saved_game_clock(), SavedGameFilter filter = SavedGameFilter::single_player,
        ProgressiveSaveList::Reader reader = {});
    [[nodiscard]] presentation::ui::SavedGameListing list() const override;
    [[nodiscard]] bool poll() override;
    void prioritize(std::string_view name) override;
    void cancel() override;
    [[nodiscard]] bool background_erase() const override { return true; }
    [[nodiscard]] presentation::ui::DeleteResult erase(std::string_view name) override;
    [[nodiscard]] std::filesystem::path directory() const override { return directory_; }
private:
    std::filesystem::path directory_;
    SavedGameClock calendar_;
    SavedGameFilter filter_;
    mutable std::uint64_t version_{};
    ProgressiveSaveList reader_;
};

// Explicit worker operation: ordinary list() never performs admission. Each playable row's file is read and parsed once
// here (#9041); `admission` (its refusal, empty when admitted) and `observe` both get that parsed save.
[[nodiscard]] presentation::ui::SavedGameListing checked_saved_game_listing(const DirectorySavedGameStore&,
    const std::function<std::string(const checkpoint::Checkpoint&)>& admission,
    const std::function<void(std::string_view, const checkpoint::Checkpoint&)>& observe = {});

// Installed-mod name by key ("workshop:<id>"), empty when the mod is not installed or its name is unknown.
// A callback supplied to SavedGameModBlock must be safe to call on a worker and outlive an in-flight call.
using InstalledModNames = std::function<std::string(const std::string& key)>;
[[nodiscard]] std::string saved_game_mod_details(std::span<const std::uint8_t> bytes,
    const mods::ModDescription& mounted, const InstalledModNames& installed = {});
// Read/compare on a worker. Empty text means no definite mod difference; structural
// failures remain failures and cannot be accepted by a mod confirmation.
// The mod lines name each mod the way the rows do (installed-mod name, then the saved name, then the id).
[[nodiscard]] core::Result<std::string> saved_game_mod_prompt(
    const presentation::ui::SavedGameRequest&, const mods::ModDescription& mounted, const InstalledModNames& installed = {});
// One saved mod's display name: "Name [id]" for a named Workshop mod, else the saved name or the id. Shared by the rows
// and the confirmation lines.
[[nodiscard]] std::string saved_game_mod_display_name(const mods::DescriptionEntry& entry, const InstalledModNames& installed);
enum class SavedGameRestoreStage { checkpoint, owner_start, reconstruction };
[[nodiscard]] std::string saved_game_restore_refusal(const core::Diagnostic& diagnostic,
    SavedGameRestoreStage stage = SavedGameRestoreStage::checkpoint);
// #10814: the mod lines to add to a restore refusal for differing game data ("Missing mod: ..."), so a missing mod is named;
// empty for any other refusal or without a definite mod difference. Reads the save: call it where the load already blocks.
[[nodiscard]] std::string saved_game_refusal_mods(const core::Diagnostic& diagnostic,
    const presentation::ui::SavedGameRequest& request, const mods::ModDescription& mounted,
    const InstalledModNames& installed = {});
[[nodiscard]] std::optional<mods::ModDescription> saved_game_mod_description(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::optional<mods::ModDescription> saved_game_mod_description(const checkpoint::Checkpoint& saved);
[[nodiscard]] std::string saved_game_mod_details(const std::optional<mods::ModDescription>& saved,
    const mods::ModDescription& mounted, const InstalledModNames& installed = {});

// #9023: the singleplayer Load Game screen's mods block. A worker reads and compares the selected save;
// until it finishes the block says so, afterwards it is the same text as the multiplayer dialog's.
class SavedGameModBlock final {
public:
    explicit SavedGameModBlock(std::filesystem::path directory);
    ~SavedGameModBlock();
    [[nodiscard]] std::string text(std::string_view name, const mods::ModDescription& mounted,
        const InstalledModNames& installed = {}) const;
private:
    struct State;
    std::shared_ptr<State> state_;
};

// The staging picker refreshes an already checked snapshot. Reading the list never touches disk.
class SnapshotSavedGameStore final : public presentation::ui::SavedGameStore {
public:
    SnapshotSavedGameStore(std::shared_ptr<DirectorySavedGameStore> source, presentation::ui::SavedGameListing listing,
        std::map<std::string, std::optional<mods::ModDescription>> details = {})
        : source_(std::move(source)), listing_(std::move(listing)), details_(std::move(details)) {}
    [[nodiscard]] presentation::ui::SavedGameListing list() const override { return listing_; }
    [[nodiscard]] presentation::ui::DeleteResult erase(std::string_view name) override;
    [[nodiscard]] std::filesystem::path directory() const override { return source_->directory(); }
    [[nodiscard]] std::string details(std::string_view name, const mods::ModDescription& mounted,
        const InstalledModNames& installed = {}) const {
        const auto found = details_.find(std::string(name));
        return found == details_.end() ? std::string("Mods: unavailable (the save file could not be read)") : saved_game_mod_details(found->second, mounted, installed);
    }
private:
    std::shared_ptr<DirectorySavedGameStore> source_;
    presentation::ui::SavedGameListing listing_;
    std::map<std::string, std::optional<mods::ModDescription>> details_;
};

} // namespace eawr::viewer
