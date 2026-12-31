#include "../support/runtime_path.hpp"
// The Load Game screen's saved-game list (MNU-39, WGS-155/156/161): the rows the viewer's save-directory
// adapter builds from checkpoint saves, in the retail order (the in-game dialog's key, reserved slots
// first, newest first, equal keys in file order) with the retail columns (the name or the localized
// reserved label, then the local date and time), and the directory store's list and scoped delete.

#include "../../apps/viewer/src/saved_games.hpp"
#include "../../apps/viewer/src/checkpoint_lobby_model.hpp"

#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/mods/display_names.hpp"
#include "eawr/platform/saved_games.hpp"
#include "../../src/platform/galactic/live_save_transport.hpp"
#include "../../src/platform/galactic/save_repository.hpp"
#include "ui_test_support.hpp"
#include "../support/fsync_probe.hpp"

#include <atomic>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {
namespace ui = eawr::presentation::ui;
namespace fs = std::filesystem;
namespace cp = eawr::checkpoint;
using eawr::viewer::CalendarTime;
using eawr::viewer::SavedGameClock;
using eawr::viewer::SavedGameFile;

void expect(const bool condition, const std::string& message) { eawr::test::ui::expect(condition, message.c_str()); }

// UTC as the "local" zone, so the expected text is the same on every machine.
SavedGameClock fixed_clock() {
    SavedGameClock result;
    result.local = [](const std::int64_t seconds) {
        std::int64_t days = seconds / 86400;
        std::int64_t rest = seconds % 86400;
        if (rest < 0) {
            rest += 86400;
            --days;
        }
        days += 719468;
        const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
        const std::int64_t day_of_era = days - era * 146097;
        const std::int64_t year_of_era =
            (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
        const std::int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
        const std::int64_t month_index = (5 * day_of_year + 2) / 153;
        const std::int64_t day = day_of_year - (153 * month_index + 2) / 5 + 1;
        const std::int64_t month = month_index < 10 ? month_index + 3 : month_index - 9;
        const std::int64_t year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
        return CalendarTime{static_cast<int>(year), static_cast<int>(month), static_cast<int>(day),
                            static_cast<int>(rest / 3600), static_cast<int>(rest % 3600 / 60),
                            static_cast<int>(rest % 60)};
    };
    result.format = [](const CalendarTime& time) {
        return std::to_string(time.year) + "-" + std::to_string(time.month) + "-" + std::to_string(time.day) + " "
            + std::to_string(time.hour) + ":" + std::to_string(time.minute) + ":" + std::to_string(time.second);
    };
    return result;
}

constexpr std::int64_t morning = 1'760'000'000;  // 2025-10-09 08:53:20 UTC

SavedGameFile file(const std::string& name, const std::optional<std::int64_t> written, const std::string& problem = {}) {
    SavedGameFile value;
    value.name = name;
    value.description = name == "Auto Save" ? "[AutoSave]" : name == "Quick Save" ? "[QuickSave]" : name;
    value.last_write_seconds = written;
    value.problem = problem;
    return value;
}

std::vector<std::string> names(const std::vector<ui::LoadGameEntry>& rows) {
    std::vector<std::string> out;
    for (const auto& row : rows) out.push_back(row.file_name);
    return out;
}

void row_order_and_columns() {
    const std::vector<SavedGameFile> files = {
        file("Alpha", morning - 7200),
        file("Quick Save", morning - 90'000),
        file("Bravo", morning),
        file("Charlie", morning - 7200), // the same minute as Alpha: file order breaks the tie
        file("Auto Save", morning - 500'000),
        file("Delta", morning - 86'400),
    };
    const auto rows = eawr::viewer::saved_game_entries(files, fixed_clock());
    expect(names(rows) == std::vector<std::string>{"Auto Save", "Quick Save", "Bravo", "Alpha", "Charlie", "Delta"},
           "reserved slots come first (auto, then quick), then the newest save first, ties in file order");

    expect(rows[0].kind == ui::EntryKind::saved_game && rows[0].label_key == "TEXT_GUI_AUTO_SAVE"
               && rows[0].text == "[AutoSave]",
           "the auto save carries its localized label key and the stored description as the fallback");
    expect(rows[1].label_key == "TEXT_GUI_QUICK_SAVE" && rows[1].text == "[QuickSave]", "the quick save likewise");
    expect(rows[2].label_key.empty() && rows[2].text == "Bravo", "an ordinary save shows its stored name");
    expect(rows[2].date_text == "2025-10-9 8:53:20", "the date column is the formatted local write time");
    expect(rows[2].playable && rows[2].problem.empty() && rows[2].file_name == "Bravo",
           "a readable save is playable and keyed by its stored name");
}

void unreadable_and_undated() {
    const std::vector<SavedGameFile> files = {
        file("Damaged", morning, "payload SHA-256 differs from the header: the checkpoint is damaged"),
        file("Undated", std::nullopt),
        file("Fine", morning - 60),
    };
    const auto rows = eawr::viewer::saved_game_entries(files, fixed_clock());
    expect(names(rows) == std::vector<std::string>{"Damaged", "Fine", "Undated"},
           "an unreadable save is still listed, and a save with no write time sorts as the epoch (last)");
    expect(!rows[0].playable && rows[0].problem.find("damaged") != std::string::npos,
           "an unreadable save cannot be loaded and says why");
    expect(rows[2].date_text.empty() && rows[2].modified_unix == 0, "a save with no write time has no date");
}

void list_limit() {
    std::vector<SavedGameFile> files;
    for (int index = 0; index < 120; ++index) {
        // Zero-padded names: the files are already in name order, as the store gives them.
        std::string name = "Save" + std::string(index < 10 ? "00" : index < 100 ? "0" : "") + std::to_string(index);
        files.push_back(file(name, morning - index * 60));
    }
    const auto rows = eawr::viewer::saved_game_entries(files, fixed_clock());
    expect(rows.size() == eawr::viewer::saved_game_list_limit, "the load list shows the first 100 slots");
    expect(rows.front().file_name == "Save000" && rows.back().file_name == "Save099",
           "the first 100 files are the ones listed, newest first");
}

void names_rule() {
    using eawr::platform::valid_saved_game_name;
    expect(valid_saved_game_name("Quick Save") && valid_saved_game_name("a-b_c 9"), "letters, digits, space, - and _");
    expect(!valid_saved_game_name("") && !valid_saved_game_name(" lead") && !valid_saved_game_name("trail "),
           "no empty name and no edge spaces");
    expect(!valid_saved_game_name("a/b") && !valid_saved_game_name("..") && !valid_saved_game_name("a.b")
               && !valid_saved_game_name("caf\xC3\xA9"),
           "no separators, dots or non-ASCII");
    expect(valid_saved_game_name(std::string(64, 'x')) && !valid_saved_game_name(std::string(65, 'x')),
           "at most 64 characters");
}

void write_file(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::uint8_t> checkpoint_bytes(const std::uint64_t tick, const std::uint16_t flags) {
    cp::Checkpoint value;
    value.header.flags = flags;
    value.header.completed_tick = tick;
    value.header.galactic_frame = tick / 3;
    auto written = cp::write_checkpoint(value);
    expect(written.has_value(), "the fixture checkpoint writes");
    return written ? std::move(written).value() : std::vector<std::uint8_t>{};
}

// The bytes of the empty checkpoint the GPU case's fixture writer (tests/presentation/renderer/test_load_game.py)
// produces for tick 90 with the galaxy flag: this build must read and write the same layout.
constexpr const char* python_fixture_hex =
    "45415752434b5000010002000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00005a000000000000001e000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

void fixture_layout() {
    const std::vector<std::uint8_t> bytes = checkpoint_bytes(90, cp::flag_galaxy);
    static constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (const std::uint8_t byte : bytes) {
        hex += digits[byte >> 4U];
        hex += digits[byte & 15U];
    }
    expect(hex == python_fixture_hex, "the written checkpoint has the layout the GPU case's fixtures use");
}

void directory_store() {
    const fs::path root = fs::temp_directory_path() / "eawr-saved-games-tests";
    fs::remove_all(root);
    const fs::path saves = root / "saves";
    write_file(saves / "Alpha.eawrsave", checkpoint_bytes(90, cp::flag_galaxy));
    write_file(saves / "Bravo.eawrsave", checkpoint_bytes(120, cp::flag_galaxy | cp::flag_child));
    write_file(saves / "Auto Save.eawrsave", checkpoint_bytes(30, cp::flag_galaxy));
    write_file(saves / "Broken.eawrsave", {'n', 'o', 't', ' ', 'a', ' ', 's', 'a', 'v', 'e'});
    write_file(saves / "notes.txt", {'x'});
    write_file(saves / "bad name!.eawrsave", checkpoint_bytes(1, cp::flag_galaxy));
    write_file(root / "Outside.eawrsave", checkpoint_bytes(1, cp::flag_galaxy));
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(saves / "Alpha.eawrsave", now - std::chrono::hours(5));
    fs::last_write_time(saves / "Bravo.eawrsave", now - std::chrono::hours(1));
    fs::last_write_time(saves / "Auto Save.eawrsave", now - std::chrono::hours(30));
    fs::last_write_time(saves / "Broken.eawrsave", now - std::chrono::hours(2));

    eawr::viewer::DirectorySavedGameStore store(saves, fixed_clock(), false);
    expect(store.directory() == saves, "the store names its directory");
    std::string problem;
    const auto found = store.files(problem);
    expect(problem.empty() && found.size() == 4, "the store lists the valid save names only");
    expect(found.size() == 4 && found[0].name == "Alpha" && found[1].name == "Auto Save" && found[2].name == "Bravo"
               && found[3].name == "Broken",
           "the files come in name order");
    if (found.size() == 4) {
        expect(found[0].problem.empty() && found[0].completed_tick == 90 && found[0].galactic_frame == 30 && !found[0].child
                   && found[0].bytes > 0,
               "a save's header facts are read");
        expect(found[2].child && found[2].completed_tick == 120, "a save made in a battle says so");
        expect(found[1].description == "[AutoSave]", "the auto save slot stores its reserved description");
        expect(!found[3].problem.empty(), "a file that is not a checkpoint is listed with its problem");
    }
    const ui::SavedGameListing listing = store.list();
    expect(listing.problem.empty()
               && names(listing.entries) == std::vector<std::string>{"Auto Save", "Bravo", "Broken", "Alpha"},
           "the listing is in retail order: auto save, then newest first");
    expect(listing.entries.size() == 4 && !listing.entries[2].playable, "the broken save is not playable");

    expect(store.erase("../Outside") == ui::DeleteResult::outside_store, "a name that climbs out is refused");
    expect(store.erase("sub/Alpha") == ui::DeleteResult::outside_store, "a path is refused");
    expect(store.erase("bad name!") == ui::DeleteResult::outside_store, "an invalid name is refused");
    expect(store.erase("Nothere") == ui::DeleteResult::missing, "a missing save is reported");
    expect(fs::exists(root / "Outside.eawrsave") && fs::exists(saves / "Alpha.eawrsave"), "refused deletes touch nothing");

    std::error_code link_error;
    fs::create_symlink(root / "Outside.eawrsave", saves / "Linked.eawrsave", link_error);
    if (!link_error) {
        expect(store.erase("Linked") == ui::DeleteResult::outside_store, "a link in the directory is refused");
        expect(fs::exists(root / "Outside.eawrsave"), "the link's target is intact");
        fs::remove(saves / "Linked.eawrsave", link_error);
    }

    expect(store.erase("Alpha") == ui::DeleteResult::deleted && !fs::exists(saves / "Alpha.eawrsave"),
           "a confirmed delete removes the file");
    expect(fs::exists(saves / "Bravo.eawrsave") && names(store.list().entries).size() == 3,
           "the other saves stay");

    eawr::viewer::DirectorySavedGameStore missing(root / "never-made", fixed_clock());
    const ui::SavedGameListing none = missing.list();
    expect(none.entries.empty() && none.problem.empty(), "a save directory that does not exist yet lists nothing");
    eawr::viewer::DirectorySavedGameStore unset(fs::path{}, fixed_clock());
    expect(!unset.list().problem.empty() && unset.erase("Alpha") == ui::DeleteResult::outside_store,
           "no directory is a problem and deletes nothing");
    fs::remove_all(root);
}

void campaign_admission() {
    const fs::path root = fs::temp_directory_path() / fs::path(std::u8string(u8"eawr-admission-\u03a3-\U0001f600"));
    fs::remove_all(root);
    const auto encoded = root.generic_u8string();
    const std::string directory(encoded.begin(), encoded.end());
    cp::Checkpoint value;
    value.header.flags = cp::flag_galaxy;
    value.header.completed_tick = 123;
    eawr::platform::LiveSaveCampaign identity{"Mod Campaign", "Mod Set", "Mod Faction", "Hard", 7, false};
    value.sections.push_back(eawr::platform::save_detail::encode_campaign(identity));
    auto bytes = cp::write_checkpoint(value);
    expect(bytes.has_value(), "authored save fixture writes");
    if (!bytes) return;
    expect(eawr::platform::save_detail::write(directory, "Authored", bytes.value(), false).has_value(),
           "the repository publishes a save under a Unicode directory");
    auto slot = eawr::platform::read_save_slot(directory, "Authored");
    expect(slot && slot.value().campaign == identity && slot.value().completed_tick == 123,
           "the restore seam reads the authored identity under a Unicode directory");
    expect(eawr::platform::save_detail::list(directory).has_value(), "the session repository lists Unicode paths");
    // FES-05: Resume Game needs the single-player [AutoSave]; a multiplayer host's has the same name.
    expect(!eawr::viewer::autosave_listed(root), "no autosave, nothing to resume");
    const fs::path autosave = root / (std::string(eawr::viewer::autosave_name) + ".eawrsave");
    write_file(autosave, bytes.value());
    expect(eawr::viewer::autosave_listed(root), "a single-player autosave can be resumed");
    write_file(autosave, {'n', 'o', 'p', 'e'});
    expect(!eawr::viewer::autosave_listed(root), "a damaged autosave is not offered");
    identity.multiplayer = true;
    value.sections[0] = eawr::platform::save_detail::encode_campaign(identity);
    bytes = cp::write_checkpoint(value);
    if (bytes) write_file(autosave, bytes.value());
    expect(!eawr::viewer::autosave_listed(root), "a multiplayer autosave is not offered");
    fs::remove(autosave);
    if (bytes) write_file(root / "Multiplayer.eawrsave", bytes.value());
    // #8876: a save one player wrote after the match ended carries a mark; an agreed save keeps the version 3 bytes.
    expect(value.sections[0].version == 3, "an agreed multiplayer save keeps section version 3");
    auto alone = identity; alone.this_pc_only = true;
    auto marked = value; marked.sections[0] = eawr::platform::save_detail::encode_campaign(alone);
    expect(marked.sections[0].version == 5 && marked.sections[0].bytes.size() == value.sections[0].bytes.size() + 1,
           "the mark is one byte more, in version 5");
    const auto read_back = eawr::platform::save_detail::decode_campaign(marked);
    expect(read_back && read_back.value() == alone, "the mark round-trips");
    auto damaged = marked; damaged.sections[0].bytes.back() = 0;
    expect(!eawr::platform::save_detail::decode_campaign(damaged), "a version 5 section without the mark is refused");
    damaged.sections[0].bytes.pop_back();
    expect(!eawr::platform::save_detail::decode_campaign(damaged), "a version 5 section cut before the mark is refused");
    const auto marked_bytes = cp::write_checkpoint(marked);
    if (marked_bytes) write_file(root / "Lost.eawrsave", marked_bytes.value());
    write_file(root / "Synthetic.eawrsave", checkpoint_bytes(90, cp::flag_galaxy));
    auto store = std::make_shared<eawr::viewer::DirectorySavedGameStore>(root, fixed_clock());
    const auto rows = store->list().entries;
    expect(rows.size() == 2, "single-player rows exclude multiplayer saves");
    write_file(root / "Broken.eawrsave", {'n', 'o', 'p', 'e'});
    eawr::viewer::DirectorySavedGameStore multiplayer(root, fixed_clock(), eawr::viewer::SavedGameFilter::multiplayer);
    const auto mp_rows = multiplayer.list().entries;
    expect(mp_rows.size() == 4, "multiplayer list excludes single-player saves but retains unknown saves");
    for (const auto& row : mp_rows) {
        expect(row.this_pc_only == (row.file_name == "Lost"), "only the save of one PC carries the mark in the list");
        if (row.file_name == "Multiplayer" || row.file_name == "Lost") expect(row.playable, "multiplayer campaign is admitted");
        else expect(!row.playable && !row.problem.empty(), "unreadable or unidentified saves retain their reason");
    }
    fs::remove(root / "Lost.eawrsave");
    auto source = std::make_shared<eawr::viewer::DirectorySavedGameStore>(root, fixed_clock(), eawr::viewer::SavedGameFilter::multiplayer);
    const auto ui_thread = std::this_thread::get_id();
    std::size_t admissions = 0;
    bool worker_admission = false;
    auto listing = std::async(std::launch::async, [&] {
        return eawr::viewer::checked_saved_game_listing(*source, [&](const cp::Checkpoint&) {
            ++admissions; worker_admission = std::this_thread::get_id() != ui_thread;
            return std::string("checkpoint: saved_campaign_or_control_unavailable");
        });
    }).get();
    expect(worker_admission && admissions == 1, "only a readable multiplayer row is admitted on the worker");
    for (const auto& row : listing.entries) if (row.file_name == "Multiplayer")
        expect(!row.playable && row.problem == "checkpoint: saved_campaign_or_control_unavailable",
            "an incompatible multiplayer save stays in the list with its backend refusal");
    auto snapshot = std::make_shared<eawr::viewer::SnapshotSavedGameStore>(source, std::move(listing));
    write_file(root / "Added after scan.eawrsave", checkpoint_bytes(100, cp::flag_galaxy));
    ui::LoadGameModel cached({}, snapshot); cached.refresh(); cached.refresh();
    expect(cached.visible().size() == 3 && admissions == 1,
        "staging picker refreshes the checked snapshot without scanning disk or rerunning admission");
    fs::remove(root / "Added after scan.eawrsave");
    fs::remove(root / "Broken.eawrsave");
    ui::LoadGameModel model(root / "replays", store);
    model.set_saved_load_unavailable({});
    model.refresh();
    for (std::size_t i = 0; i < model.visible().size(); ++i) {
        model.select(i);
        const auto& row = model.visible()[i];
        if (row.file_name == "Authored") {
            expect(row.text == "Authored" && model.can_load(), "campaign metadata stays hidden on an admitted row");
            const auto request = model.saved_request();
            expect(request && request->directory == root && request->name == "Authored", "request preserves Unicode directory");
        } else {
            expect(!model.can_load() && !model.saved_request() && model.can_delete() && !row.problem.empty(),
                   "a synthetic save remains deletable with its load refusal");
        }
    }
    // Earlier multiplayer slots still consume the 100-slot scan budget (WGS-161).
    for (int index = 0; index < 100; ++index)
        write_file(root / ("A Multiplayer " + std::to_string(index) + ".eawrsave"), bytes.value());
    expect(store->list().entries.empty(), "the 100-slot scan limit precedes multiplayer filtering");
    fs::remove_all(root);
}

// #9041: the multiplayer save list's worker reads the admission and the mods of a save from one parse of its file.
void checked_listing_parses_once() {
    namespace mods = eawr::mods;
    namespace work = eawr::core::work;
    const fs::path root = fs::temp_directory_path() / "eawr-checked-listing-parses";
    fs::remove_all(root);
    const mods::ModDescription recorded{true, {{mods::DescriptionKeyKind::workshop, "workshop:1", "Alpha", "1", std::array<std::uint8_t, 32>{}}}};
    const auto save = [&](const char* name, const bool with_mods) {
        cp::Checkpoint value;
        value.header.flags = cp::flag_galaxy;
        if (with_mods) value.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, true, *mods::encode_description(recorded)});
        value.sections.push_back(eawr::platform::save_detail::encode_campaign({"Campaign", "Set", "Faction", "Hard", 7, true}));
        const auto bytes = cp::write_checkpoint(value);
        expect(bytes.has_value(), "the multiplayer fixture writes");
        if (bytes) write_file(root / (std::string(name) + ".eawrsave"), bytes.value());
    };
    save("Modded", true);
    save("Refused", true);
    save("Unrecorded", false);
    write_file(root / "Damaged.eawrsave", {'n', 'o', 'p', 'e'});
    const auto source = std::make_shared<eawr::viewer::DirectorySavedGameStore>(root, fixed_clock(), eawr::viewer::SavedGameFilter::multiplayer);
    const auto before_list = work::Snapshot::take();
    expect(source->list().entries.size() == 4, "the plain list shows every multiplayer save");
    const auto list_parses = work::Snapshot::take().since(before_list, work::Kind::checkpoint_parse);

    std::map<std::string, std::optional<mods::ModDescription>> details;
    std::string observed;
    const auto before = work::Snapshot::take();
    auto listing = eawr::viewer::checked_saved_game_listing(*source, [&](const cp::Checkpoint& saved) {
        const auto campaign = eawr::platform::save_detail::decode_campaign(saved);
        expect(campaign && campaign.value() && campaign.value()->multiplayer, "admission gets the parsed save");
        return observed == "Refused" ? std::string("refused by the room") : std::string{};
    }, [&](const std::string_view name, const cp::Checkpoint& saved) {
        observed = name;
        details.emplace(name, eawr::viewer::saved_game_mod_description(saved));
    });
    const auto parses = work::Snapshot::take().since(before, work::Kind::checkpoint_parse);
    expect(parses == list_parses + 3, "admission and mod list share one parse of each playable save, got "
        + std::to_string(parses - list_parses) + " for 3 saves");
    for (const auto& row : listing.entries) {
        expect(row.playable == (row.file_name == "Modded" || row.file_name == "Unrecorded"), "only admitted saves are playable: " + row.file_name);
        if (row.file_name == "Refused") expect(row.problem == "refused by the room", "a refused save keeps its reason");
    }
    const eawr::viewer::SnapshotSavedGameStore snapshot(source, std::move(listing), std::move(details));
    for (const auto* name : {"Modded", "Refused"})
        expect(snapshot.details(name, recorded) == "Mods:\n- Alpha (installed)\nMatches mounted mods", "the parsed save gives its mod rows");
    expect(snapshot.details("Unrecorded", recorded) == eawr::viewer::saved_game_mod_details(std::nullopt, recorded),
        "a save without a mod list keeps its text");
    expect(snapshot.details("Damaged", recorded) == "Mods: unavailable (the save file could not be read)", "a damaged save keeps its text");
    fs::remove_all(root);
}

// #6490: the in-game Save page shows names only, so it must not read the saves.
void names_only_listing() {
    const fs::path root = fs::temp_directory_path() / "eawr-names-only-saves";
    fs::remove_all(root);
    const auto missing = eawr::platform::list_saved_game_names(root);
    expect(missing && missing.value().empty(), "a missing directory has no names");
    expect(!eawr::platform::list_saved_game_names({}), "no directory is a failure, as for the full list");
    fs::create_directories(root / "Folder.eawrsave"); // cannot be read as a file: only the full list may notice
    for (const char* name : {"Bravo.eawrsave", "Alpha.eawrsave", "bad.name.eawrsave", "Notes.txt"})
        std::ofstream(root / name, std::ios::binary) << "not a save";
    const auto names = eawr::platform::list_saved_game_names(root);
    expect(names && names.value() == std::vector<std::string>{"Alpha", "Bravo", "Folder"},
           "the names of every slot, damaged ones included, in stored order");
    const auto slots = eawr::platform::list_saved_games(root);
    expect(slots && names && slots.value().size() == names.value().size(), "both lists hold the same slots");
    for (std::size_t index = 0; slots && names && index < slots.value().size(); ++index)
        expect(slots.value()[index].name == names.value()[index] && slots.value()[index].diagnostic,
               "the full list names the same slot and reports its damage");
    fs::remove_all(root);
}

// Each round starts the session's disk-write seam and the session-free menu seam
// together. Assertions run after both threads join; no sleeps or timing thresholds.
// #6491: a save asks for its contents on the disk before they replace the previous save.
void save_is_flushed() {
    if (!eawr::testing::fsync_probe) return;
    const fs::path root = fs::temp_directory_path() / "eawr-flushed-save";
    fs::remove_all(root);
    eawr::testing::fsynced.clear();
    expect(eawr::platform::save_detail::write(root.string(), "Flushed", checkpoint_bytes(90, cp::flag_galaxy), false).has_value(),
           "the save is written");
    const auto& paths = eawr::testing::fsynced;
    expect(paths.size() == 2 && paths[0].find("/Flushed.eawrsave.eawr-") != std::string::npos
               && paths[1] == fs::canonical(root).generic_string(),
           "the staged save and then its folder are put on the disk");
    fs::remove_all(root);
}

void concurrent_repository_access() {
    const fs::path root = fs::temp_directory_path() / "eawr-concurrent-saves";
    fs::remove_all(root);
    const auto encoded = root.generic_u8string();
    const std::string directory(encoded.begin(), encoded.end());
    const auto bytes = checkpoint_bytes(90, cp::flag_galaxy);
    expect(eawr::platform::save_detail::write(directory, "Anchor", bytes, false).has_value(),
           "the stable slot is seeded");
    std::barrier round(2);
    bool writes_ok = true;
    bool listings_ok = true;
    bool deletes_ok = true;
    std::thread writer([&] {
        for (int index = 0; index < 64; ++index) {
            round.arrive_and_wait();
            writes_ok = eawr::platform::save_detail::write(directory, "Racing", bytes, true).has_value() && writes_ok;
            round.arrive_and_wait();
        }
    });
    std::thread menu([&] {
        for (int index = 0; index < 64; ++index) {
            round.arrive_and_wait();
            const auto listed = eawr::platform::list_saved_games(root);
            if (!listed) listings_ok = false;
            else {
                bool anchor = false;
                for (const auto& slot : listed.value()) {
                    anchor = anchor || slot.name == "Anchor";
                    listings_ok = !slot.diagnostic && slot.completed_tick == 90 && listings_ok;
                }
                listings_ok = anchor && listings_ok;
            }
            // The menu owns Anchor; its delete must succeed regardless of the
            // concurrent writer's progress on Racing.
            const auto erased = eawr::platform::delete_saved_game(root, "Anchor");
            deletes_ok = erased.has_value() && deletes_ok;
            const auto restored = eawr::platform::save_detail::write(directory, "Anchor", bytes, false);
            deletes_ok = restored.has_value() && deletes_ok;
            // Racing may have been published before or after this delete.
            (void)eawr::platform::delete_saved_game(root, "Racing");
            round.arrive_and_wait();
        }
    });
    writer.join();
    menu.join();
    expect(writes_ok, "concurrent session writes publish complete saves");
    expect(listings_ok, "menu listings are complete snapshots during saves");
    expect(deletes_ok, "menu deletes and recreates its stable slot during saves");
    const auto anchor = eawr::platform::read_save_slot(directory, "Anchor");
    expect(anchor && !anchor.value().diagnostic && anchor.value().completed_tick == 90,
           "the shared repository remains readable after both threads join");
    fs::remove_all(root);
}

// A save directory whose name no ANSI code page holds (Greek, and U+1F600 outside the BMP): the listing and
// the delete go through the path itself, and a narrowing through the code page would fast-fail the process.
void unicode_directory() {
    const fs::path root =
        fs::temp_directory_path() / fs::path(std::u8string(u8"eawr-saved-\u03A3\u03B1\u03B2-\U0001F600"));
    fs::remove_all(root);
    const fs::path saves =
        root / fs::path(std::u8string(u8"\u0391\u03B8\u03AE\u03BD\u03B1 \U0001F600")) / "saves";
    write_file(saves / "Alpha.eawrsave", checkpoint_bytes(90, cp::flag_galaxy));
    write_file(saves / "Bravo.eawrsave", checkpoint_bytes(120, cp::flag_galaxy));
    write_file(saves / "Broken.eawrsave", {'n', 'o', 'p', 'e'});

    eawr::viewer::DirectorySavedGameStore store(saves, fixed_clock(), false);
    std::string problem;
    const auto found = store.files(problem);
    expect(problem.empty() && found.size() == 3, "a Unicode save directory lists its saves");
    if (found.size() == 3) {
        expect(found[0].name == "Alpha" && found[0].completed_tick == 90 && found[0].problem.empty(),
               "a save under a Unicode directory is read");
        expect(!found[2].problem.empty(), "a damaged save under a Unicode directory keeps its problem");
    }
    expect(store.erase("Alpha") == ui::DeleteResult::deleted && !fs::exists(saves / "Alpha.eawrsave"),
           "a delete under a Unicode directory removes the file");
    expect(store.erase("Alpha") == ui::DeleteResult::missing, "the deleted save is gone");
    expect(store.list().entries.size() == 2, "the other saves stay");
    fs::remove_all(root);
}

void checkpoint_screen_models() {
    namespace net = eawr::net;
    namespace sim = eawr::sim;
    sim::galactic::MpRoster roster;
    roster.campaign = "Mod campaign";
    sim::galactic::MpRosterPlayer player{};
    player.player = 4; player.faction = "Mod faction"; roster.players.push_back(player);
    sim::galactic::Seat seat{};
    seat.seat_id = {11}; seat.player = 4; seat.kind = sim::SeatKind::human; seat.active = true;
    roster.seats.push_back(seat);
    seat.seat_id = {19}; roster.seats.push_back(seat);
    seat.seat_id = {21}; seat.active = false; roster.seats.push_back(seat);
    const std::vector<net::SetupSeat> bindings{{0, {19}, 4}, {1, {11}, 4}};
    const std::vector<net::PeerIndex> peers{0, 3};
    net::SaveTransferView progress{}; progress.total = 1024; progress.received = 512;
    auto host = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0,
        progress, "Host description", "Host date", "");
    expect(host.can_assign && !host.can_accept && host.rows[0] == "Description: Host description",
        "host sees its metadata and can assign while acceptance waits for restore");
    expect(host.rows[4] == "Required humans: 2", "inactive saved humans are not required and cannot be assigned");
    // #8890: one player for two saved human seats: the other seat is played by the computer from the load.
    const std::vector<net::SetupSeat> one_player{{0, {11}, 4}};
    const auto fewer = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, one_player, {0}, 0, progress, "", "", "");
    expect(fewer.rows[4] == "Humans present: 1 of 2" && fewer.rows[5] == "AI plays Mod faction (seat 19)",
        "fewer players than saved humans: the lobby names the faction the AI plays");
    expect(eawr::viewer::checkpoint_vacant_seats(roster, one_player).size() == 1 && eawr::viewer::checkpoint_vacant_seats(roster, bindings).empty(),
        "only an active saved human seat that no player holds is vacant");
    {
        // #9094: the room options Apply sets come from one helper (the lobby screen and the GC acceptance reload share it).
        auto saved = roster;
        saved.cheats_permitted = true; saved.vote_timeout_seconds = 45;
        sim::galactic::MpRosterPlayer other{}; other.player = 5; other.faction_id = 9; other.faction = "Other faction";
        saved.players.push_back(other);
        net::GalacticLobbyOptions room{};
        room.cheats_permitted = false; room.vote_timeout = 30; room.rows.resize(7);
        const auto humans = eawr::viewer::checkpoint_humans(saved);
        const std::set<sim::SeatId> assigned{sim::SeatId{11}};
        const auto one = eawr::viewer::checkpoint_room_options(room, saved, humans, 77, assigned, {});
        expect(one.campaign == "Mod campaign" && one.seed == 77 && one.cheats_permitted && one.vote_timeout == 45 && one.rows.size() == 2,
            "the save's campaign, seed, cheats flag and vote timeout replace the room's, one row per saved player");
        expect(one.rows[0].player == 4 && one.rows[0].human && one.rows[1].player == 5 && !one.rows[1].human,
            "a faction with a held saved human seat is a human row; any other faction is the computer's");
        expect(!eawr::viewer::checkpoint_room_options(room, saved, humans, 77, {}, {}).rows[0].human,
            "a saved human seat nobody holds is no human row");
        expect(eawr::viewer::checkpoint_room_options(room, saved, humans, 77, {}, {5}).rows[1].human,
            "a faction a player joins or takes back a departed seat of is a human row");
        // #14110: the save's auto-resolve rules, its fingerprint included, replace the room's choice.
        saved.auto_resolve_selection = net::galactic_lobby_auto_resolve_rules(true, false); saved.auto_resolve_selection.fingerprint = 42;
        expect(eawr::viewer::checkpoint_room_options(room, saved, humans, 77, assigned, {}).auto_resolve_selection == saved.auto_resolve_selection,
            "a resumed room carries the saved auto-resolve rules");
        saved.vote_timeout_seconds = 0;
        expect(eawr::viewer::checkpoint_room_options(room, saved, humans, 77, assigned, {}).vote_timeout == 30,
            "a save that recorded no vote timeout keeps the room's value");
    }
    auto guest = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3,
        progress, "", "", "");
    auto guest_with_metadata = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3,
        progress, "Host description", "Host date", "");
    expect(guest_with_metadata.rows[0] == "Description: Host description" && guest_with_metadata.rows[1] == "Date: Host date",
        "joiner displays the host's saved-game metadata");
    expect(!guest.can_assign && !guest.can_accept && guest.rows[0] == "Description: unavailable"
        && guest.rows[1] == "Date: unavailable", "joiner has read-only summary with explicit unavailable host metadata");
    expect(guest.rows[5].find("your assigned seat") != std::string::npos
        && guest.rows[6].find("your assigned seat") == std::string::npos,
        "joiner assignment follows stable peer mapping and sparse saved seat IDs");
    expect(guest.progress == "Transfer: 0.0 / 0.1 MB", "a tiny transfer does not display a zero total");
    {
        net::SaveTransferView large{}; large.received = 49610752; large.total = 104293268;
        const auto large_guest = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3, large, "", "", "");
        expect(large_guest.progress == "Transfer: 49.6 / 104.3 MB", "transfer uses decimal megabytes");
        net::SaveTransferView small{}; small.received = 250000; small.total = 750000;
        const auto small_guest = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3, small, "", "", "");
        expect(small_guest.progress == "Transfer: 0.3 / 0.8 MB", "sub-MB transfer rounds at the midpoint");
    }
    {   // #7858: "Transfer: 0 / 0 bytes" never shows; the host only shows restore states; a fully received file is the restore's turn.
        const auto has_transfer = [](const auto& model) {
            return std::any_of(model.rows.begin(), model.rows.end(), [](const auto& row) { return row.find("Transfer:") != std::string::npos; });
        };
        net::SaveTransferView empty{};
        const auto host_zero = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0, empty, "", "", "");
        const auto guest_zero = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3, empty, "", "", "");
        const auto host_bytes = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0, progress, "", "", "");
        net::SaveTransferView whole{}; whole.total = 1024; whole.received = 1024;
        const auto guest_whole = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3, whole, "", "", "");
        expect(!has_transfer(host_zero) && !has_transfer(guest_zero) && !has_transfer(host_bytes) && !has_transfer(guest_whole),
            "no 0 / 0 transfer line; the host has none; a fully received file has none");
        expect(has_transfer(guest), "a guest still sees real byte progress while the file arrives");
    }
    expect(guest.rows[5].find("Mod faction") != std::string::npos, "without a lookup the saved-seat line keeps the identity");
    const auto named = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3,
        progress, "", "", "", [](const std::string& faction) { return faction == "Mod faction" ? std::string("Mod Display") : faction; });
    expect(named.rows[5] == "Seat 11 - Mod Display (human) - your assigned seat"
            && named.rows[5].find("Mod faction") == std::string::npos,
        "saved-seat lines show the faction display name the screen passes in (#6086)");
    {   // #6156: a loaded save shows the battle-vote timeout it recorded; a save that recorded none shows no line.
        const auto none = std::any_of(guest.rows.begin(), guest.rows.end(), [](const auto& row) { return row.find("Battle vote timeout") != std::string::npos; });
        auto timed = roster; timed.vote_timeout_seconds = 45;
        const auto shown = eawr::viewer::checkpoint_lobby_model(false, true, timed, 90, bindings, peers, 3, progress, "", "", "");
        expect(!none && std::find(shown.rows.begin(), shown.rows.end(), "Battle vote timeout: 45 s") != shown.rows.end(),
            "the saved battle vote timeout is shown in the load summary");
    }
    {   // #14110: host and guest read the saved auto-resolve rules in the load summary, in the caption texts the screen passes in.
        const auto caption = [](const std::string& key) {
            return key == "TEXT_AR_RULE" ? std::string("Rules") : key == "TEXT_AR_MODERN" ? std::string("New")
                : key == "TEXT_AR_ORIGINAL" ? std::string("Old") : key == "TEXT_AR_DIFFICULTY" ? std::string("Difficulty counts") : key;
        };
        for (const bool as_host : {true, false}) {
            const auto rows_of = [&](const sim::galactic::MpRoster& from) {
                return eawr::viewer::checkpoint_lobby_model(as_host, true, from, 90, bindings, peers, as_host ? 0U : 3U, progress, "", "", "",
                    eawr::viewer::IdentityFactionName{}, "", caption).rows;
            };
            const auto has = [](const auto& rows, const std::string& line) { return std::find(rows.begin(), rows.end(), line) != rows.end(); };
            const auto any = [](const auto& rows, const std::string& part) {
                return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.find(part) != std::string::npos; });
            };
            const auto original = rows_of(roster);
            expect(has(original, "Rules: Old") && !any(original, "Difficulty counts"), "an Original save shows its rules and no difficulty line");
            auto modern = roster; modern.auto_resolve_selection = net::galactic_lobby_auto_resolve_rules(true, false);
            const auto shown = rows_of(modern);
            expect(has(shown, "Rules: New") && has(shown, "Difficulty counts: Off"), "a Modern save shows its rules and the saved difficulty choice");
        }
    }
    progress.agreed = true; progress.restored = true;
    guest = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3,
        progress, "", "", "");
    expect(!guest.can_accept, "a guest never has to accept a saved game");
    expect(eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 3, progress, "", "", "").can_accept,
        "restore agreement enables the host's Start");
    eawr::core::Diagnostic refusal{}; refusal.message = "checkpoint: duplicate_saved_seat";
    progress.refusal = refusal;
    guest = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3,
        progress, "", "", "");
    expect(!guest.can_accept && guest.refusal == refusal.message
        && guest.rows.back() == "Refused: checkpoint: duplicate_saved_seat", "backend refusal survives intact in the summary");
    {   // #7858: a restore in progress is a status row, never "Refused"; a real refusal still is; a host cancel reads as one.
        progress.refusal.reset();
        const auto busy = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0, progress, "", "", "",
            eawr::viewer::IdentityFactionName{}, "Restoring saved game... please wait (1:30)");
        expect(busy.rows.front() == "Restoring saved game... please wait (1:30)" && busy.refusal.empty() && !busy.can_accept
            && std::none_of(busy.rows.begin(), busy.rows.end(), [](const auto& row) { return row.find("Refused") != std::string::npos; }),
            "a restore in progress is a status line, not a refusal");
        eawr::core::Diagnostic cancelled{}; cancelled.message = "checkpoint transfer: selection_cleared";
        progress.refusal = cancelled;
        const auto after_cancel = eawr::viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 3, progress, "", "", "");
        expect(after_cancel.rows.back().find("The host cancelled the restore") != std::string::npos && !after_cancel.can_accept,
            "a guest sees that the host cancelled the restore");
        progress.refusal.reset();
    }
    progress.refusal.reset();
    host = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0,
        progress, "", "", "Apply saved seats");
    expect(progress.agreed && !host.can_accept, "a pending mapping problem blocks acceptance even with previous agreement");
    progress = {};
    host = eawr::viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0, progress, "", "", "");
    expect(!host.can_accept, "a reset transfer cannot retain acceptance without a new restore agreement");
    expect(eawr::viewer::checkpoint_staging_title("Host game", "Reading saved game") == "Reading saved game"
        && eawr::viewer::checkpoint_staging_title("Host game", "") == "Host game",
        "staging title returns to its original caption when load status clears");
}

void checkpoint_worker_keeps_frames_responsive() {
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<bool> returned;
    auto response = returned.get_future();
    std::thread caller([gate, &returned] {
        auto work = eawr::viewer::checkpoint_work([gate] { gate.wait(); return 1; });
        bool frames = true;
        for (int frame = 0; frame < 10; ++frame)
            frames = frames && work.wait_for(std::chrono::seconds(0)) == std::future_status::timeout;
        work = {}; // leaving the picker must not wait for a stuck worker
        returned.set_value(frames);
    });
    const bool prompt = response.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    release.set_value();
    caller.join();
    expect(prompt && response.get(), "checkpoint work permits frames and cancellation while restore is blocked");
}

// #8911: a refused saved computer-player state reads as one plain sentence in the lobby panel; any other refusal keeps its text.
void checkpoint_panel_text_is_plain_for_the_computer_player_state() {
    eawr::core::Diagnostic stock; stock.code = "EAWR-GCAI-RUNTIME-0001"; stock.message = "galactic AI stock provider absent: actual typed actor";
    eawr::core::Diagnostic chain; chain.message = "native restore failed: x (the rollback then failed too: y)";
    eawr::core::Diagnostic other; other.code = "EAWR-NET-1609"; other.message = "the saved game needs another mod";
    const auto plain = eawr::viewer::checkpoint_panel_text(stock);
    expect(plain == eawr::viewer::checkpoint_panel_text(chain) && plain.find("computer-player") != std::string::npos
        && plain.find("provider") == std::string::npos && plain.find("rollback") == std::string::npos, "the AI restore refusals read as one plain sentence");
    expect(eawr::viewer::checkpoint_panel_text(other) == other.message, "any other refusal keeps its own message");
    // After the #8912 merge the lobby shows checkpoint_failure_text: the AI sentence must survive the transfer-code mapping, and a
    // transfer code still gets its own sentence.
    expect(eawr::viewer::checkpoint_failure_text(stock) == plain && eawr::viewer::checkpoint_failure_text(chain) == plain,
        "a refused computer-player state still shows the plain sentence in the lobby panel");
    eawr::core::Diagnostic transfer; transfer.message = "checkpoint transfer: host_disconnected";
    expect(eawr::viewer::checkpoint_failure_text(transfer) == eawr::viewer::checkpoint_refusal_text(transfer.message)
        && eawr::viewer::checkpoint_failure_text(transfer) != transfer.message, "a transfer refusal code still reads as its sentence");
    expect(eawr::viewer::checkpoint_failure_text(other) == other.message, "any other refusal still keeps its own message");
}
// #5512: the saved-game listing reads and checks every save on a worker. The lobby abandons it after a bounded time and
// dropping the future must neither wait for the worker nor stop the worker from finishing on its own copy.
void checkpoint_listing_is_bounded_and_abandonable() {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    expect(!eawr::viewer::checkpoint_listing_expired(start, start + std::chrono::seconds(29)), "a listing younger than the limit keeps waiting");
    expect(eawr::viewer::checkpoint_listing_expired(start, start + eawr::viewer::checkpoint_listing_limit), "a listing at the limit is given up");
    expect(eawr::viewer::checkpoint_listing_limit <= std::chrono::seconds(60), "the limit is a bounded, short wait");
    expect(!eawr::viewer::checkpoint_listing_expired(start, start + std::chrono::milliseconds(1999), std::chrono::milliseconds(2000))
               && eawr::viewer::checkpoint_listing_expired(start, start + std::chrono::milliseconds(2000), std::chrono::milliseconds(2000)),
           "a harness can shorten the limit to milliseconds");
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::atomic<bool> finished{false};
    auto listing = eawr::viewer::checkpoint_work([gate, &finished] { gate.wait(); finished = true; return 7; });
    const auto before = Clock::now();
    listing = {};   // what the lobby does on expiry
    expect(Clock::now() - before < std::chrono::seconds(2) && !listing.valid(), "abandoning a blocked listing returns at once");
    release.set_value();
    const auto limit = Clock::now() + std::chrono::seconds(10);
    while (!finished && Clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    expect(finished, "the abandoned worker still finishes on its own");
}

void checkpoint_restore_orchestration() {
    using Job = eawr::viewer::CheckpointRestoreJob<int, int>;
    using State = eawr::viewer::CheckpointRestoreState;
    const int room = 7, changed_room = 8;
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<bool> frame_result;
    auto returned = frame_result.get_future();
    std::thread caller([&] {
        Job job;
        const auto end = Job::Clock::now() + std::chrono::seconds(10);
        bool frames = job.submit(1, room, end, [gate] { gate.wait(); return 42; });
        for (int frame = 0; frame < 10; ++frame)
            frames = frames && job.poll(1, &room, Job::Clock::now()).state == State::pending;
        frames = frames && !job.submit(2, room, end, [] { return 0; });
        frame_result.set_value(frames);
        gate.wait();
        const auto limit = Job::Clock::now() + std::chrono::seconds(5);
        while (Job::Clock::now() < limit && job.poll(2, &room, Job::Clock::now()).state == State::pending)
            std::this_thread::yield();
    });
    const bool prompt = returned.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    release.set_value();
    caller.join();
    expect(prompt && returned.get(), "restore submission returns and frame polls progress while work is blocked");

    const auto finish = [](Job& job, std::uint64_t request, const int* current) {
        const auto end = Job::Clock::now() + std::chrono::seconds(5);
        auto result = job.poll(request, current, Job::Clock::now());
        while (result.state == State::pending && Job::Clock::now() < end) {
            std::this_thread::yield(); result = job.poll(request, current, Job::Clock::now());
        }
        return result.state;
    };
    const auto deadline = Job::Clock::now() + std::chrono::seconds(10);
    Job stale; expect(stale.submit(3, room, deadline, [] { return 3; }), "stale request submitted");
    expect(finish(stale, 4, &room) == State::stale, "changed request discards completed work");
    Job changed; expect(changed.submit(5, room, deadline, [] { return 5; }), "room test submitted");
    expect(finish(changed, 5, &changed_room) == State::room_changed, "changed room rejects completed work");
    Job throwing; expect(throwing.submit(6, room, deadline, []() -> int { throw std::runtime_error("restore"); }), "throwing work submitted");
    expect(finish(throwing, 6, &room) == State::failed, "current restore exception becomes a failure");
    Job stale_throw; expect(stale_throw.submit(7, room, deadline, []() -> int { throw std::runtime_error("restore"); }), "stale throwing work submitted");
    expect(finish(stale_throw, 8, &room) == State::stale, "stale restore exception is consumed");
    // #7858: the restore of a heavy-mod campaign needs minutes, so nothing gives up on it: a restore still running at 30, 90 and 120 s
    // and past the slow mark stays pending, and its result still publishes when it finishes.
    {
        std::promise<void> slow_release; auto slow_gate = slow_release.get_future().share();
        Job slow; const auto began = Job::Clock::now();
        expect(slow.submit(11, room, began, [slow_gate] { slow_gate.wait(); return 11; }), "slow restore submitted");
        for (const int seconds : {1, 30, 90, 120, 5 * 60 + 1, 20 * 60})
            expect(slow.poll(11, &room, began + std::chrono::seconds(seconds)).state == State::pending,
                "a slow restore stays pending, never timed out (" + std::to_string(seconds) + " s)");
        expect(slow.active() && slow.started() == began, "the job keeps its start for the elapsed-time line");
        slow_release.set_value();
        expect(finish(slow, 11, &room) == State::ready, "a restore that finished late still publishes");
    }
    {   // Cancel restore (#7858): the lobby stops waiting and the worker is told to stop; no second restore starts beside it.
        std::promise<void> cancel_release; auto cancel_gate = cancel_release.get_future().share();
        std::atomic<bool> worker_done{false}, saw_cancel{false};
        Job cancelled; expect(cancelled.submit(12, room, Job::Clock::now(), [cancel_gate, &worker_done, &saw_cancel](const std::atomic<bool>& stop) {
            // A work that takes the cancel flag checks it between its phases; this one has a long phase and one boundary.
            cancel_gate.wait(); saw_cancel = stop.load(); worker_done = true; return 12; }), "cancellable restore submitted");
        const auto before = Job::Clock::now();
        cancelled.cancel();
        expect(Job::Clock::now() - before < std::chrono::seconds(2) && !cancelled.active(), "cancel returns at once and frees the job");
        expect(cancelled.finishing(), "a cancelled worker that is still running is finishing");
        expect(!cancelled.submit(13, room, Job::Clock::now(), [] { return 13; }), "a second restore cannot start while a cancelled one still runs");
        expect(!cancelled.active(), "the refused submit left nothing running");
        cancel_release.set_value();
        const auto limit = Job::Clock::now() + std::chrono::seconds(10);
        while ((!worker_done || cancelled.finishing()) && Job::Clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        expect(worker_done && saw_cancel, "the cancelled worker saw the cancel flag and ended");
        expect(!cancelled.finishing(), "finishing ends with the worker");
        expect(cancelled.submit(14, room, Job::Clock::now(), [] { return 14; }), "a new restore starts once the cancelled worker has ended");
        expect(finish(cancelled, 14, &room) == State::ready, "the restarted restore publishes");
    }
    {   // A cooperative worker ends early when cancelled: it stops at the next phase boundary, long before its full length.
        std::atomic<int> phases_run{0};
        Job early; expect(early.submit(15, room, Job::Clock::now(), [&phases_run](const std::atomic<bool>& stop) {
            for (int phase = 0; phase < 200; ++phase) {
                if (stop.load()) return -1;
                std::this_thread::sleep_for(std::chrono::milliseconds(20)); ++phases_run;
            }
            return 15; }), "phased restore submitted");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        early.cancel();
        const auto limit = Job::Clock::now() + std::chrono::seconds(3);
        while (early.finishing() && Job::Clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        expect(!early.finishing() && phases_run < 100, "cancel ends the work early (" + std::to_string(phases_run.load()) + " of 200 phases ran)");
    }
    expect(eawr::viewer::checkpoint_finishing_text() == "Finishing the cancelled restore...", "the busy line while a cancelled restore ends");
    {   // The lobby lines: a busy state with the elapsed time, a slow mark that is still not a refusal, and the elapsed clock.
        using std::chrono::seconds;
        expect(eawr::viewer::checkpoint_restoring_text(seconds(42)) == "Restoring saved game... please wait (0:42)", "restoring line shows elapsed m:ss");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(125)) == "Restoring saved game... please wait (2:05)", "elapsed minutes and padded seconds");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(90), true).find("waiting for the other players") != std::string::npos,
            "the host's wait for the guests says so");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(42), false, 2, 4) == "Restoring: step 2 of 4 (0:42)", "#8912: the line says which step the restore is at");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(42), false, 0, 4) == "Restoring: step 1 of 4 (0:42)", "a restore that has not reported yet is at step 1");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(90), true, 3, 4).find("step 3 of 4") != std::string::npos, "the wait for the guests says their step");
        expect(eawr::viewer::checkpoint_restoring_text(seconds(5 * 60 + 3), false, 3, 4).find("step 3 of 4") != std::string::npos, "the slow line keeps the step");
        for (const char* code : {"restore_heartbeat_lost", "host_disconnected", "restored_offer_differs_from_early_offer", "restore_deadline"}) {
            const auto text = eawr::viewer::checkpoint_refusal_text(std::string("checkpoint transfer: ") + code);
            expect(text.find(code) == std::string::npos && text.find("checkpoint transfer") == std::string::npos && text.back() == '.',
                "#8912: a restore refusal code reads as a plain sentence");
        }
        expect(eawr::viewer::checkpoint_refusal_text("checkpoint transfer: peer_disconnected") == "checkpoint transfer: peer_disconnected",
            "every other refusal is shown as before");
        {   // #9795: a refusal the transfer holds always reads as a cause, with the silent guests named; never empty.
            using Names = std::vector<std::pair<std::uint32_t, std::string>>;
            const Names names{{0, "Halk"}, {1, "Marcus"}, {3, "Fordo"}};
            const auto idle = [](const std::string& who) {
                eawr::core::Diagnostic refusal; refusal.code = "EAWR-NET-SAVE-REFUSED";
                refusal.message = "checkpoint transfer: idle_progress_deadline: peer" + who + " sent no progress for 30 s"; return refusal;
            };
            expect(eawr::viewer::checkpoint_transfer_problem(idle(" 1"), names)
                    == "checkpoint transfer: idle_progress_deadline: peer 1 (Marcus) sent no progress for 30 s",
                "the idle refusal names the silent guest");
            expect(eawr::viewer::checkpoint_transfer_problem(idle("s 1, 3"), names)
                    == "checkpoint transfer: idle_progress_deadline: peers 1 (Marcus), 3 (Fordo) sent no progress for 30 s",
                "the idle refusal names every silent guest");
            expect(eawr::viewer::checkpoint_transfer_problem(idle(" 2"), names)
                    == "checkpoint transfer: idle_progress_deadline: peer 2 sent no progress for 30 s",
                "a peer without a name keeps its number");
            expect(eawr::viewer::checkpoint_transfer_problem(idle(" 1")).find("peer 1 sent no progress") != std::string::npos,
                "no names given: the message is kept");
            eawr::core::Diagnostic silent; silent.code = "EAWR-NET-SAVE-REFUSED";
            expect(!eawr::viewer::checkpoint_transfer_problem(silent).empty()
                    && eawr::viewer::checkpoint_transfer_problem(silent).find("EAWR-NET-SAVE-REFUSED") != std::string::npos,
                "a refusal with no message still gives a cause");
            expect(eawr::viewer::checkpoint_transfer_problem(std::nullopt).empty(), "no refusal, no problem");
            eawr::core::Diagnostic cancelled; cancelled.code = "EAWR-NET-SAVE-REFUSED"; cancelled.message = "checkpoint transfer: selection_cleared";
            expect(eawr::viewer::checkpoint_transfer_problem(cancelled).empty(), "the host's own cancel is not a problem to explain");
            {   // A peer number is guest-controlled text: too long for a number, or not digits, keeps its text and never throws.
                const std::string huge = "99999999999999999999999999";
                const auto shown = eawr::viewer::checkpoint_transfer_problem(idle("s 1, " + huge + ", 3"), names);
                expect(shown == "checkpoint transfer: idle_progress_deadline: peers 1 (Marcus), " + huge + ", 3 (Fordo) sent no progress for 30 s",
                    "an over-long peer number keeps its plain text");
                expect(eawr::viewer::checkpoint_transfer_problem(idle(" 4294967296"), names).find("peer 4294967296 sent") != std::string::npos,
                    "a number just past 32 bits keeps its plain text");
                expect(eawr::viewer::checkpoint_transfer_problem(idle(" x"), names).find("peer x sent no progress") != std::string::npos,
                    "a non-numeric peer keeps its text");
            }
            expect(eawr::viewer::checkpoint_name_silent_peers("checkpoint transfer: peer_disconnected", names) == "checkpoint transfer: peer_disconnected",
                "other refusals are not rewritten");
        }
        const auto slow = eawr::viewer::checkpoint_restoring_text(seconds(5 * 60 + 3));
        expect(slow.find("Still waiting") != std::string::npos && slow.find("5:03") != std::string::npos
            && slow.find("Refused") == std::string::npos && slow.find("timed out") == std::string::npos, "past the slow mark the line is still not a refusal");
    }
    // #7878: a 90 s restore while the room's revision, status text, readiness and host mod description keep moving, with the
    // same players and settings, finishes and publishes; a player joining or leaving during it is a real change.
    struct Lobby { int players; int settings; int revision; int status; bool ready; bool operator==(const Lobby&) const = default; };
    using LobbyJob = eawr::viewer::CheckpointRestoreJob<int, Lobby>;
    const auto same_players = [](const Lobby& a, const Lobby& b) { return a.players == b.players && a.settings == b.settings; };
    const Lobby start{2, 4, 1, 0, false};
    std::promise<void> long_release; auto long_gate = long_release.get_future().share();
    LobbyJob quiet; const auto from = LobbyJob::Clock::now();
    expect(quiet.submit(12, start, from, [long_gate] { long_gate.wait(); return 12; }, same_players),
        "restore with a room comparison submitted");
    Lobby now_room = start;
    bool pending = true;
    for (int second = 1; second <= 90; ++second) {
        ++now_room.revision; now_room.status = second; now_room.ready = second % 2 == 0;
        pending = pending && quiet.poll(12, &now_room, from + std::chrono::seconds(second)).state == State::pending;
    }
    expect(pending, "periodic status, readiness and revision updates keep a 90 s restore pending");
    long_release.set_value();
    const auto wait_end = LobbyJob::Clock::now() + std::chrono::seconds(5);
    auto finished = quiet.poll(12, &now_room, from + std::chrono::seconds(91));
    while (finished.state == State::pending && LobbyJob::Clock::now() < wait_end) {
        std::this_thread::yield(); finished = quiet.poll(12, &now_room, from + std::chrono::seconds(91));
    }
    expect(finished.state == State::ready && finished.value && *finished.value == 12,
        "a restore with no real room change finishes and publishes after 90 s of quiet updates");
    for (const auto& real : {Lobby{1, 4, 9, 9, true}, Lobby{3, 4, 9, 9, true}, Lobby{2, 5, 9, 9, true}}) {
        LobbyJob changed_job; Lobby submitted_room = start;
        expect(changed_job.submit(13, submitted_room, LobbyJob::Clock::now() + std::chrono::seconds(10), [] { return 13; }, same_players),
            "restore for a real change submitted");
        auto result = changed_job.poll(13, &real, LobbyJob::Clock::now());
        const auto end = LobbyJob::Clock::now() + std::chrono::seconds(5);
        while (result.state == State::pending && LobbyJob::Clock::now() < end) {
            std::this_thread::yield(); result = changed_job.poll(13, &real, LobbyJob::Clock::now());
        }
        expect(result.state == State::room_changed && !result.value && changed_job.submitted_room()
                && changed_job.submitted_room()->players == 2,
            "a player leaving or joining, or the settings changing, during the restore is a room change and keeps the submitted room");
    }
}

// A canvas-layer expression of the lobby sources: an integer, or screen_layer plus or minus an integer.
std::optional<int> layer_value(const std::string& expression, const int screen_layer) {
    static const std::regex form(R"(^\s*(screen_layer|[0-9]+)\s*(?:([+-])\s*([0-9]+))?\s*$)");
    std::smatch parts;
    if (!std::regex_match(expression, parts, form)) return std::nullopt;
    int value = parts[1] == "screen_layer" ? screen_layer : std::stoi(parts[1]);
    if (parts[2].matched) value += (parts[2] == "+" ? 1 : -1) * std::stoi(parts[3]);
    return value;
}

// #5512: the Load Game list is a child canvas layer of the lobby, and both are full-viewport input-stopping modal layers.
// Canvas layers with the same index draw and hit-test in an order nobody chose, so a list on the lobby's index can end up
// under the lobby's modal with its dialog invisible while every click is eaten. The list must sit strictly above the
// lobby for as long as it is open, under the message boxes (100), and the lobby must get its own index back on close.
void load_list_layer_is_above_the_lobby() {
    const auto read = [](const char* name) {
        std::ifstream input(eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "apps/viewer/src", EAWR_VIEWER_SOURCE_DIR) / name);
        expect(input.is_open(), std::string(name) + " is readable");
        return std::string{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    };
    const std::string internal = read("lan_lobby_screen_internal.hpp");
    const std::string source = read("lan_lobby_screen_checkpoint.cpp");
    std::smatch constant;
    expect(std::regex_search(internal, constant, std::regex(R"(inline constexpr int screen_layer = ([0-9]+);)")), "the lobby layer constant is present");
    if (constant.empty()) return;
    const int lobby_home = std::stoi(constant[1]);
    const auto open_start = source.find("void EawrLanLobby::open_checkpoint_list()");
    const auto open_end = source.find("void EawrLanLobby::checkpoint_chosen", open_start);
    const auto close_start = source.find("void EawrLanLobby::checkpoint_closed()");
    expect(open_start != std::string::npos && open_end != std::string::npos && close_start != std::string::npos, "the list open and close functions are present");
    if (open_start == std::string::npos || open_end == std::string::npos || close_start == std::string::npos) return;
    const std::string open = source.substr(open_start, open_end - open_start);
    const std::string close = source.substr(close_start, open_start - close_start);
    std::optional<int> list_layer;
    std::optional<int> lobby_layer;
    const std::regex set_layer(R"((screen->)?set_layer\(([^;]*)\);)");
    for (auto it = std::sregex_iterator(open.begin(), open.end(), set_layer); it != std::sregex_iterator(); ++it) {
        const auto value = layer_value((*it)[2], lobby_home);
        expect(value.has_value(), "an open-list layer assignment is an integer or screen_layer plus or minus an integer: " + (*it)[0].str());
        if (!value) continue;
        ((*it)[1].matched ? list_layer : lobby_layer) = value;
    }
    expect(list_layer.has_value(), "opening the list assigns the list's layer");
    if (!list_layer) return;
    expect(*list_layer < 100, "the list stays under the message boxes (layer 100)");
    expect(*list_layer > lobby_layer.value_or(lobby_home),
           "the list is strictly above the lobby while it is open: equal canvas layers tie in an unspecified order");
    const auto restored = close.find("set_layer(screen_layer)");
    expect(restored != std::string::npos, "closing the list returns the lobby to its own layer");
}

void checkpoint_apply_uses_background_restore() {
    std::ifstream input(eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "apps/viewer/src", EAWR_VIEWER_SOURCE_DIR) / "lan_lobby_screen_checkpoint.cpp");
    expect(input.is_open(), "checkpoint lobby source is readable");
    const std::string source{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const auto start = source.find("void EawrLanLobby::apply_checkpoint_selection()");
    const auto end = source.find("void EawrLanLobby::refresh_checkpoint_staging()", start);
    expect(start != std::string::npos && end != std::string::npos, "checkpoint Apply source is present");
    if (start == std::string::npos || end == std::string::npos) return;
    const auto apply = source.substr(start, end - start);
    expect(apply.find("select_checkpoint(") == std::string::npos, "Apply must not restore synchronously");
    expect(apply.find("checkpoint_prepare.submit(") != std::string::npos, "Apply submits background restore");
}

// #6178 F2: the two screen call sites that fit the seat assignment to the room read the room's peers, not just its size, and an
// unassigned peer is labelled in its combo. The screen needs a running Godot, so these read the source (as the Apply test above).
void checkpoint_screen_reconciles_by_peer() {
    std::ifstream input(eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "apps/viewer/src", EAWR_VIEWER_SOURCE_DIR) / "lan_lobby_screen_checkpoint.cpp");
    expect(input.is_open(), "checkpoint lobby source is readable");
    const std::string source{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    std::size_t calls = 0;
    for (auto at = source.find("viewer::reconcile_checkpoint_bindings("); at != std::string::npos;
         at = source.find("viewer::reconcile_checkpoint_bindings(", at + 1)) ++calls;
    // The two real call sites and three layout fixtures: a restore in progress (#7858), a converted save (#7881) and a save of several sides (hot join).
    expect(calls == 5, "exactly the two screen call sites and the three layout fixtures fit the assignment to the room (found " + std::to_string(calls) + ")");
    const auto read = source.find("void EawrLanLobby::process_checkpoint_read()");
    const auto select = source.find("void EawrLanLobby::new_campaign()", read);
    expect(read != std::string::npos && select != std::string::npos, "the saved-game read source is present");
    if (read != std::string::npos && select != std::string::npos) {
        const auto body = source.substr(read, select - read);
        const auto record = body.find("checkpoint_bound_peers.push_back(seat.peer)");
        const auto fit = body.find("{}, {}, impl.checkpoint_bound_peers");
        expect(record != std::string::npos && body.find("reconcile_checkpoint_bindings(") != std::string::npos
            && fit != std::string::npos,
            "reading a save fits the first assignment to the room's peers and records them");
        // The fit reads the recorded peers, so recording them comes first.
        expect(record != std::string::npos && fit != std::string::npos && record < fit,
            "the room's peers are recorded before the first assignment is fitted to them");
    }
    const auto refresh = source.find("void EawrLanLobby::refresh_checkpoint_staging()");
    expect(refresh != std::string::npos, "the staging refresh source is present");
    if (refresh != std::string::npos) {
        const auto body = source.substr(refresh);
        const auto call = body.find("reconcile_checkpoint_bindings(");
        const auto close = body.find(");", call);
        expect(call != std::string::npos && close != std::string::npos
            && body.substr(call, close - call).find("impl.checkpoint_bindings, impl.checkpoint_bound_peers, room_peers") != std::string::npos,
            "a room change keeps each assignment with its PEER: the previous peers and the new ones are passed");
        const auto record = body.find("impl.checkpoint_bound_peers = std::move(room_peers)", close);
        expect(record != std::string::npos, "the peers the assignment was fitted to are recorded after the fit");
        expect(body.find("no saved seat (not in the save)") == std::string::npos
            && body.find("-> Join ") != std::string::npos && body.find("bindings[i].seat.value == 0") != std::string::npos,
            "a peer beyond the save's humans is offered Join <faction> in its combo, never a refusal (#7869)");
        expect(body.find("checkpoint: extra_human_seat") == std::string::npos, "Apply never refuses an extra human (#7869)");
    }
}

// #8999: the name resolver behind installed_mod_name, one test per step of modinfo > launcher > folder > id.
void mod_display_name_order() {
    namespace mods = eawr::mods;
    const auto launcher = mods::parse_launcher_mod_names(
        R"({"version":1,"names":{"workshop:111":"Launcher One","222":"Launcher Two","workshop:333":"  ","444":5,"workshop:555":"Workshop item 555"}})");
    expect(launcher.size() == 2 && launcher.at("workshop:111") == "Launcher One" && launcher.at("workshop:222") == "Launcher Two",
        "launcher names parse: bare ids become workshop keys, blank, non-text and placeholder names are dropped");
    expect(mods::parse_launcher_mod_names("not json").empty() && mods::parse_launcher_mod_names("[1]").empty(), "malformed launcher names are ignored");
    expect(mods::parse_launcher_mod_names(R"({"version":2,"names":{"111":"A"}})").empty()
        && mods::parse_launcher_mod_names(R"({"names":{"111":"A"}})").empty(), "another or missing version is ignored");
    {
        const auto file = fs::temp_directory_path() / "eawr-mod-names-8999.json";
        { std::ofstream out(file, std::ios::binary); out << R"({"version":1,"names":{"workshop:7":"Seven"}})"; }
        const auto read = mods::read_launcher_mod_names_file(mods::steam::path_to_utf8(file));
        expect(read.size() == 1 && read.at("workshop:7") == "Seven", "the names file is read");
        std::error_code ec; fs::remove(file, ec);
        expect(mods::read_launcher_mod_names_file(mods::steam::path_to_utf8(file)).empty(), "a missing names file is ignored");
    }
    expect(mods::parse_launcher_mod_names("{\"version\":1,\"names\":{\"111\":\"" + std::string(mods::max_launcher_names_bytes, 'x') + "\"}").empty(), "an oversized launcher argument is ignored whole");
    expect(mods::resolve_display_name("workshop:111", "Modinfo One", launcher, "111") == "Modinfo One", "modinfo name wins over the launcher name");
    expect(mods::resolve_display_name("workshop:111", "Workshop item 111", launcher, "111") == "Launcher One",
        "no modinfo name (placeholder): the launcher name");
    expect(mods::resolve_display_name("workshop:999", "Workshop item 999", launcher, "999").empty(),
        "a Workshop mod with neither name stays unnamed, so the row shows the id (a Workshop folder is only the id)");
    expect(mods::resolve_display_name("mods:My Mod", "", launcher, "My Mod") == "My Mod", "a local mod falls back to its folder name");
    expect(mods::resolve_display_name("mods:x", "", {}, "").empty(), "nothing known: empty, the id is the caller's last resort");
    expect(mods::clean_display_name("a\nb  ") == "a b", "control characters become spaces and the ends are trimmed");
    // The Load Game rows: the three owner mods now read by name, an unnamed one by id.
    mods::DescriptionEntry e; e.kind = mods::DescriptionKeyKind::workshop; e.version = "1"; e.checksum = std::array<std::uint8_t, 32>{};
    auto row = [&](const std::string& id) { auto r = e; r.key = "workshop:" + id; r.name = "Workshop item " + id; return r; };
    const mods::ModDescription saved{true, {row("111"), row("222"), row("999")}};
    const auto installed = [&](const std::string& key) { return mods::resolve_display_name(key, "", launcher, ""); };
    const auto text = eawr::viewer::saved_game_mod_details(saved, saved, installed);
    expect(text.find("- Launcher One [111] (installed)\n- Launcher Two [222] (installed)\n- 999 (installed)") != std::string::npos,
        "rows show the launcher names and fall back to the Workshop id");
}

// #10337: the manager's Workshop cache names mods the launcher's per-launch file does not carry; an installed mod no source names
// reads "installed, not enabled" by id, never "not installed".
void workshop_cache_names() {
    namespace mods = eawr::mods;
    const auto cache = mods::parse_workshop_cache_titles(
        R"({"1770851727":{"title":"Remake 4.0 - [OFFICIAL]","description":"x","time_updated":1},"abc":{"title":"bad key"},"2":{"title":"  "},"3":{"title":5},"4":7,"5":{"title":"Workshop item 5"}})");
    expect(cache.size() == 1 && cache.at("workshop:1770851727") == "Remake 4.0 - [OFFICIAL]",
        "cache titles are read by numeric id; bad keys, blank, non-text and placeholder titles are dropped");
    expect(mods::parse_workshop_cache_titles("nope").empty() && mods::parse_workshop_cache_titles("[1]").empty(), "a malformed cache is ignored");
    {
        const auto file = fs::temp_directory_path() / "eawr-workshop-cache-10337.json";
        { std::ofstream out(file, std::ios::binary); out << R"({"9":{"title":"Nine"}})"; }
        expect(mods::read_workshop_cache_file(mods::steam::path_to_utf8(file)).at("workshop:9") == "Nine", "the cache file is read");
        std::error_code ec; fs::remove(file, ec);
        expect(mods::read_workshop_cache_file(mods::steam::path_to_utf8(file)).empty(), "a missing cache file is ignored");
    }
    mods::DescriptionEntry e; e.kind = mods::DescriptionKeyKind::workshop; e.version = "1"; e.checksum = std::array<std::uint8_t, 32>{};
    auto row = [&](const std::string& id) { auto r = e; r.key = "workshop:" + id; r.name = "Workshop item " + id; return r; };
    const mods::ModDescription saved{true, {row("1770851727"), row("2794270450"), row("333")}};
    // Installed but another chain is mounted: the named one shows name [id], the unnamed installed one its id, both "not enabled".
    const auto lookup = [](const std::string& key) -> std::string {
        return key == "workshop:1770851727" ? "Remake 4.0" : key == "workshop:2794270450" ? "2794270450" : "";
    };
    const auto text = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{saved}, {true, {row("333")}}, lookup);
    expect(text.find("- Remake 4.0 [1770851727] (installed, not enabled)\n- 2794270450 (installed, not enabled)\n- 333 (installed)") != std::string::npos,
        "installed but not mounted reads not enabled with the name and id; mounted reads installed");
    const auto none = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{saved}, {true, {}}, {});
    expect(none.find("- Mod not installed: 1770851727 (missing)") != std::string::npos, "an unknown mod that is not mounted reads not installed");
}

void saved_mod_details() {
    namespace mods = eawr::mods;
    mods::DescriptionEntry a; a.kind = mods::DescriptionKeyKind::workshop; a.key = "workshop:a"; a.name = "Alpha";
    a.version = "1"; a.checksum = std::array<std::uint8_t, 32>{};
    auto b = a; b.key = "workshop:b"; b.name = "Beta";
    const mods::ModDescription saved{true, {a, b}};
    const auto encoded = mods::encode_description(saved);
    expect(encoded.has_value(), "mod description encodes");
    if (!encoded) return;
    cp::Checkpoint checkpoint;
    checkpoint.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, false, *encoded});
    const auto bytes = cp::write_checkpoint(checkpoint);
    expect(static_cast<bool>(bytes), "checkpoint encodes");
    if (!bytes) return;
    const auto same = eawr::viewer::saved_game_mod_details(bytes.value(), saved);
    expect(same == "Mods:\n- Alpha (installed)\n- Beta (installed)\nMatches mounted mods", "names retain load order, one per row, and a complete match is shown");
    const auto different = eawr::viewer::saved_game_mod_details(bytes.value(), {true, {b, a}});
    expect(different.find("Different from mounted mods") != std::string::npos, "reordering is reported");
    const auto unknown = eawr::viewer::saved_game_mod_details(bytes.value(), {});
    expect(unknown.find("Match could not be fully checked") == std::string::npos && unknown.find("Not fully checked:") != std::string::npos
        && unknown.find("Mod details are incomplete.") != std::string::npos,
        "incomplete mounted information is not a match and says plainly what could not be checked");
    // Mounted info still incomplete (discovery not finished): no row may read "(installed)" or "(missing)"; it reads not checked yet.
    expect(unknown.find("(installed)") == std::string::npos && unknown.find("(missing)") == std::string::npos
        && unknown.find("- Alpha (not checked yet)\n- Beta (not checked yet)") != std::string::npos,
        "rows are not claimed installed while the mounted mods are unknown");
    // A saved mod that is identified in the incomplete mounted list is still installed; the other is unchecked.
    const auto partial = eawr::viewer::saved_game_mod_details(bytes.value(), mods::ModDescription{false, {a}});
    expect(partial.find("- Alpha (installed)\n- Beta (not checked yet)") != std::string::npos, "an identified mounted mod stays installed beside an unchecked one");
    // Three saved mods whose names are only Workshop ids: two installed (names from installed data), one missing.
    mods::DescriptionEntry x = a, y = a, z = a;
    x.key = "workshop:111"; x.name = "Workshop item 111"; y.key = "workshop:222"; y.name = "Workshop item 222";
    z.key = "workshop:333"; z.name = "Workshop item 333";
    const mods::ModDescription three{true, {x, y, z}};
    const auto names = [](const std::string& key) -> std::string {
        return key == "workshop:111" ? "Thrawn Mod" : key == "workshop:222" ? "Old Alliance" : "";
    };
    const auto rows = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{three}, {true, {x, y}}, names);
    expect(rows.find("- Thrawn Mod [111] (installed)") != std::string::npos && rows.find("- Old Alliance [222] (installed)") != std::string::npos
        && rows.find("- Mod not installed: 333 (missing)") != std::string::npos && rows.find(", ") == std::string::npos,
        "names come from installed data, one per row, the id only for the mod that is not installed");
    // #8995: a chain whose mods report no version on either side (the Workshop chain mods have no modinfo): every row is installed,
    // the version noise is gone, and a name source (the same hook the modinfo names use) replaces the bare ids.
    mods::DescriptionEntry c1 = a, c2 = a, c3 = a;
    c1.key = "workshop:3229239424"; c2.key = "workshop:2794270450"; c3.key = "workshop:1770851727";
    c1.name = "Workshop item 3229239424"; c2.name = "Workshop item 2794270450"; c3.name = "Workshop item 1770851727";
    for (auto* entry : {&c1, &c2, &c3}) entry->version.reset();
    const mods::ModDescription chain3{true, {c1, c2, c3}};
    const auto chain_ids = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{chain3}, chain3);
    expect(chain_ids == "Mods:\n- 3229239424 (installed)\n- 2794270450 (installed)\n- 1770851727 (installed)\nMatches mounted mods",
        "mods with no version on either side match quietly (no 'Could not compare the reported version')");
    const auto chain_names = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{chain3}, chain3,
        [](const std::string& key) -> std::string {
            return key == "workshop:3229239424" ? "Remake Clone Wars" : key == "workshop:2794270450" ? "Clone Wars Library" : key == "workshop:1770851727" ? "Remake Core" : "";
        });
    expect(chain_names == "Mods:\n- Remake Clone Wars [3229239424] (installed)\n- Clone Wars Library [2794270450] (installed)\n- Remake Core [1770851727] (installed)\nMatches mounted mods",
        "the display name replaces the Workshop id in every row");
    // One side reports a version: one plain line under the mod's display name; a real version change still asks.
    auto mounted_with_version = chain3;
    mounted_with_version.entries[0].version = "2";
    const auto one_sided = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{chain3}, mounted_with_version,
        [](const std::string& key) -> std::string { return key == "workshop:3229239424" ? "Remake Clone Wars" : ""; });
    expect(one_sided.find("Not fully checked:\nRemake Clone Wars [3229239424]: the save did not record a version; matched by id.") != std::string::npos
        && one_sided.find("Could not compare") == std::string::npos && one_sided.find("Workshop item") == std::string::npos,
        "a one-sided version is one plain line with the display name");
    auto saved_with_version = chain3;
    saved_with_version.entries[0].version = "1";
    const auto real = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{saved_with_version}, mounted_with_version);
    expect(real.find("(different version)") != std::string::npos && real.find("Different from mounted mods") != std::string::npos,
        "a real version mismatch stays visible");
    // #9000: no checksum on either side is no line per mod, only a remark on the result; a checksum on one side keeps its line.
    auto bare_chain = chain3;
    for (auto& entry : bare_chain.entries) entry.checksum.reset();
    expect(eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{bare_chain}, bare_chain)
        == "Mods:\n- 3229239424 (installed)\n- 2794270450 (installed)\n- 1770851727 (installed)\nMatches mounted mods (content not compared)",
        "mods without a checksum on either side match without one line each");
    auto one_checksum = bare_chain; one_checksum.entries[1].checksum = a.checksum;
    for (const auto& [from, to] : {std::pair{bare_chain, one_checksum}, std::pair{one_checksum, bare_chain}}) {
        const auto checked = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{from}, to);
        expect(checked.ends_with("\nNot fully checked:\nCould not compare the content checksum of mod: 2794270450"),
            "a checksum on one side only is still reported, for that mod alone");
    }
    // #9000: a mod that is not installed beside one with a one-sided version: the row names it, and the result is the difference.
    auto not_installed = chain3; not_installed.entries.pop_back();
    not_installed.entries[0].version = "2";
    const auto beside = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{chain3}, not_installed);
    expect(beside == "Mods:\n- 3229239424 (installed)\n- 2794270450 (installed)\n- Mod not installed: 1770851727 (missing)\nDifferent from mounted mods",
        "a missing mod stays named beside a mod whose version only one side reports");
    // A very long installed name stays whole on its own row (the dialog wraps it); it never joins the next row.
    const std::string long_name(160, 'L');
    const auto long_rows = eawr::viewer::saved_game_mod_details(std::optional<mods::ModDescription>{three}, {true, {x, y}},
        [&](const std::string& key) -> std::string { return key == "workshop:111" ? long_name : key == "workshop:222" ? "Old Alliance" : ""; });
    expect(long_rows.find("- " + long_name + " [111] (installed)\n- Old Alliance") != std::string::npos, "a long mod name is one whole row");
    const auto stored = eawr::viewer::saved_game_mod_description(bytes.value());
    expect(eawr::viewer::saved_game_mod_details(stored, saved) == same,
        "a previously read description can be compared again when mounted details finish loading");
    expect(eawr::viewer::saved_game_mod_details(std::span<const std::uint8_t>{}, saved) == "Mods: unavailable (the save's mod list could not be read)", "invalid saves do not invent mod details");
}

// #9023: the singleplayer Load Game screen shows the same mods block as the multiplayer dialog: four states.
void singleplayer_mod_block() {
    namespace mods = eawr::mods;
    const fs::path root = fs::temp_directory_path() / "eawr-sp-mod-block-tests";
    fs::remove_all(root);
    mods::DescriptionEntry a{mods::DescriptionKeyKind::workshop, "workshop:1", "Alpha", "1", std::array<std::uint8_t, 32>{}};
    auto b = a; b.key = "workshop:2"; b.name = "Beta";
    const mods::ModDescription saved{true, {a, b}};
    const auto save_with = [&](const char* name, const std::optional<mods::ModDescription>& chain, const std::uint16_t flags = cp::flag_galaxy) {
        cp::Checkpoint value;
        value.header.flags = flags;
        eawr::platform::LiveSaveCampaign identity{"Campaign", "Set", "Faction", "Hard", 7, false};
        // Sections must ascend: mod_list (12) before the campaign identity (0x8002).
        if (chain) value.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, true, *mods::encode_description(*chain)});
        value.sections.push_back(eawr::platform::save_detail::encode_campaign(identity));
        auto bytes = cp::write_checkpoint(value);
        expect(bytes.has_value(), "the singleplayer fixture writes");
        if (bytes) write_file(root / (std::string(name) + ".eawrsave"), bytes.value());
    };
    save_with("Modded", saved);
    save_with("Plain", mods::ModDescription{true, {}});
    save_with("Unrecorded", std::nullopt);
    save_with("Skirmish", std::nullopt, 0);
    write_file(root / "Damaged.eawrsave", std::vector<std::uint8_t>{1, 2, 3});
    eawr::viewer::SavedGameModBlock block(root);
    expect(block.text("Modded", saved) == "Mods: reading saved games", "the first request says the save is being read");
    const auto await_text = [&](const char* name, const mods::ModDescription& mounted) {
        std::string value;
        for (int wait = 0; wait < 500; ++wait) {
            value = block.text(name, mounted);
            if (value != "Mods: reading saved games") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return value;
    };
    const auto text = await_text("Modded", saved);
    expect(text == "Mods:\n- Alpha (installed)\n- Beta (installed)\nMatches mounted mods", "a modded save with the same mods shows names and a match");
    const auto missing = await_text("Modded", mods::ModDescription{true, {a}});
    expect(missing.find("- Beta (missing)") != std::string::npos && missing.find("Different from mounted mods") != std::string::npos,
        "a modded save with a mod not mounted names it as missing");
    const auto caller = std::this_thread::get_id();
    const auto checked_off_thread = std::make_shared<std::atomic<bool>>(false);
    const eawr::viewer::InstalledModNames lookup = [checked_off_thread, caller](const std::string&) {
        if (std::this_thread::get_id() != caller) *checked_off_thread = true;
        return std::string{};
    };
    static_cast<void>(block.text("Modded", saved, lookup));
    for (int wait = 0; wait < 500 && !checked_off_thread->load(); ++wait)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    expect(checked_off_thread->load(), "installed mod names are resolved on the metadata worker");
    const mods::ModDescription changed{true, {a}};
    save_with("Modded", changed);
    std::string refreshed;
    for (int wait = 0; wait < 500; ++wait) {
        refreshed = block.text("Modded", changed);
        if (refreshed.find("Matches mounted mods") != std::string::npos && refreshed.find("Beta") == std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(refreshed.find("Matches mounted mods") != std::string::npos && refreshed.find("Beta") == std::string::npos,
        "mod metadata refreshes when the save changes");
    expect(await_text("Plain", mods::ModDescription{true, {}}).find("Matches mounted mods") != std::string::npos,
        "an unmodded save with no mods mounted matches");
    expect(await_text("Unrecorded", saved) == "Mods: no mod list recorded", "a campaign save without a mod list says so");
    expect(await_text("Skirmish", saved).empty(), "a skirmish battle save has no mod list by design and shows no block");
    expect(await_text("Damaged", saved) == "Mods: unavailable (the save is damaged)", "a damaged save gives its reason");
    expect(await_text("Nope", saved) == "Mods: unavailable (the save file could not be read)", "an unknown row never invents mods");
    expect(block.text("../outside", saved) == "Mods: unavailable (the save file could not be read)", "invalid names never reach the metadata worker");
}

// #10814: each refusal the load dialog can show names its own reason.
void load_refusal_reasons() {
    namespace mods = eawr::mods;
    const auto root = fs::temp_directory_path() / "eawr-load-refusal-tests";
    fs::create_directories(root);
    mods::DescriptionEntry a{mods::DescriptionKeyKind::workshop, "workshop:1", "Alpha", "1", std::array<std::uint8_t, 32>{}};
    auto b = a; b.key = "workshop:2"; b.name = "Beta";
    const mods::ModDescription saved{true, {a, b}}, lacking{true, {a}};
    cp::Checkpoint checkpoint;
    checkpoint.header.flags = cp::flag_galaxy;
    checkpoint.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::session), 1, true, {0}});
    checkpoint.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, true, *mods::encode_description(saved)});
    write_file(root / "Old.eawrsave", cp::write_checkpoint(checkpoint).value());
    const auto old = eawr::viewer::saved_game_mod_prompt({root, "Old"}, lacking);
    expect(!old && old.error().message.find("save version too old") == 0
            && old.error().message.find("version 1 ") != std::string::npos,
        "an old save is refused by its version before any mod confirmation");
    checkpoint.sections.front().version = 60000;
    write_file(root / "Old.eawrsave", cp::write_checkpoint(checkpoint).value());
    const auto newer = eawr::viewer::saved_game_mod_prompt({root, "Old"}, saved);
    expect(!newer && newer.error().message.find("save version too new") == 0, "a newer save is refused as too new");

    auto bytes = cp::write_checkpoint(checkpoint).value();
    bytes.back() ^= 1;
    write_file(root / "Broken.eawrsave", bytes);
    const auto broken = eawr::viewer::saved_game_mod_prompt({root, "Broken"}, saved);
    expect(!broken && broken.error().message.find("The save file is damaged or is not a save.") == 0, "a corrupt file says so");
    expect(eawr::viewer::saved_game_restore_refusal(broken.error()).find("damaged") != std::string::npos,
        "a corrupt file says so at restore too");

    cp::Checkpoint current;
    current.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, true, *mods::encode_description(saved)});
    write_file(root / "Mods.eawrsave", cp::write_checkpoint(current).value());
    eawr::core::Diagnostic data; data.code = "EAWR-CKP-0103"; data.message = "saved by another build: the content identity differs";
    expect(eawr::viewer::saved_game_restore_refusal(data).find("game data") != std::string::npos, "differing data is named");
    const auto lines = eawr::viewer::saved_game_refusal_mods(data, {root, "Mods"}, lacking);
    expect(lines.find("Missing mod: Beta") != std::string::npos, "a missing mod is named with the data refusal: " + lines);
    expect(eawr::viewer::saved_game_refusal_mods(data, {root, "Mods"}, saved).empty(), "matching mods add no line");
    data.message = "saved campaign identity differs";
    expect(eawr::viewer::saved_game_refusal_mods(data, {root, "Mods"}, lacking).empty(), "other refusals add no mod line");
    for (const auto* name : {"Old", "Broken", "Mods"}) fs::remove(root / (std::string(name) + ".eawrsave"));
    fs::remove(root);
}

void saved_mod_load_review() {
    namespace mods = eawr::mods;
    const auto root = fs::temp_directory_path() / "eawr-mod-review-tests";
    fs::create_directories(root);
    mods::DescriptionEntry a{mods::DescriptionKeyKind::workshop, "workshop:1", "Alpha", "1", std::array<std::uint8_t, 32>{}};
    auto b = a; b.key = "workshop:2"; b.name = "Beta";
    const mods::ModDescription saved{true, {a, b}};
    cp::Checkpoint checkpoint;
    checkpoint.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::mod_list), 1, true, *mods::encode_description(saved)});
    write_file(root / "Mods.eawrsave", cp::write_checkpoint(checkpoint).value());
    const ui::SavedGameRequest selected{root, "Mods"};
    auto prompt = eawr::viewer::saved_game_mod_prompt(selected, saved);
    expect(prompt && prompt.value().empty(), "equal saved mods load without a confirmation");
    ui::SavedLoadReview review;
    review.wait(selected);
    expect(review.waiting() && !review.proceed() && !review.answer(true), "pending metadata never starts a load without a completed check");
    expect(!review.answer(false) && !review.waiting() && !review.complete("late mismatch") && !review.proceed(),
        "Cancel during hashing returns immediately and discards a late check without reviving the request");
    review.wait(selected);
    expect(review.complete({}) && review.proceed().has_value(), "a fresh load can be admitted after a cancelled wait");
    review.begin(selected, prompt.value());
    expect(review.proceed().has_value() && !review.proceed(), "equal description admits exactly one load");
    auto changed = a; (*changed.checksum)[0] = 3;
    auto version = a; version.version = "2";
    for (const auto& mounted : {mods::ModDescription{true, {a}}, mods::ModDescription{true, {b, a}},
             mods::ModDescription{true, {version, b}},
             mods::ModDescription{true, {changed, b}}, mods::ModDescription{true, {a, b, {mods::DescriptionKeyKind::mods_folder, "mods:Extra", "Extra", {}, {}}}}}) {
        prompt = eawr::viewer::saved_game_mod_prompt(selected, mounted);
        expect(prompt && prompt.value().find("Load with your current mods?") != std::string::npos,
            "missing, reordered, checksum-changed and extra mods each ask before loading");
        review.begin(selected, prompt.value());
        expect(review.needs_confirmation() && !review.proceed(), "mismatch cannot start a restore before an answer");
        expect(!review.answer(false) && !review.proceed() && !review.answer(true), "No cancels and cannot later admit the cancelled load");
        review.begin(selected, prompt.value());
        const auto admitted = review.answer(true);
        expect(admitted && admitted->name == "Mods" && admitted->directory == root && !review.answer(true),
            "Yes loads the reviewed request once, independently of later list selection");
    }
    {   // #10337: the confirmation names a missing mod the way the rows do.
        const auto lookup = [](const std::string& key) -> std::string { return key == "workshop:1" ? "Alpha Name" : ""; };
        const auto named = eawr::viewer::saved_game_mod_prompt(selected, {true, {b}}, lookup);
        expect(named && named.value().find("Missing mod: Alpha Name [1]") != std::string::npos,
            "the confirmation shows Name [id] from the installed-mod lookup");
    }
    {   // #9000: the confirmation lists the difference, not the mods that carry no checksum on either side.
        auto bare_a = a, bare_b = b; bare_a.checksum.reset(); bare_b.checksum.reset();
        checkpoint.sections.front().bytes = *mods::encode_description({true, {bare_a, bare_b}});
        write_file(root / "Bare.eawrsave", cp::write_checkpoint(checkpoint).value());
        const auto bare = eawr::viewer::saved_game_mod_prompt({root, "Bare"}, {true, {bare_a}});
        expect(bare && bare.value() == "This save used different mods or mod content.\nMissing mod: Beta\nLoad with your current mods?",
            "the confirmation has no checksum line when neither side has one");
        fs::remove(root / "Bare.eawrsave");
    }
    auto unknown = a; unknown.checksum.reset();
    prompt = eawr::viewer::saved_game_mod_prompt(selected, {true, {unknown, b}});
    expect(prompt && prompt.value().empty(), "unknown checksum stays advisory rather than inventing a difference");
    checkpoint.sections.front().bytes = {99};
    write_file(root / "Mods.eawrsave", cp::write_checkpoint(checkpoint).value());
    expect(!eawr::viewer::saved_game_mod_prompt(selected, saved), "malformed metadata fails rather than offering a bypass");
    eawr::core::Diagnostic error; error.code = "EAWR-CKP-0103"; error.message = "saved by another build: the content identity differs";
    const auto refusal = eawr::viewer::saved_game_restore_refusal(error);
    expect(refusal.find("Check its mods.") != std::string::npos && refusal.find(error.message) != std::string::npos,
        "restore refusal gives mod guidance and preserves the real diagnostic");
    for (const auto& message : {"The selected seat is unavailable.", "The campaign did not start.", "The save file could not be read."}) {
        error.code = "EAWR-SAVE-0104"; error.message = message;
        expect(eawr::viewer::saved_game_restore_refusal(error).find("Check its mods.") == std::string::npos,
            "seat, campaign and unreadable-file errors retain their cause without an unrelated mod hint");
    }
    error.code = "EAWR-CKP-0103"; error.message = "saved campaign identity differs";
    expect(eawr::viewer::saved_game_restore_refusal(error).find("Check its mods.") == std::string::npos,
        "a campaign identity mismatch is reported as its own diagnostic");
    // #8648: a refusal the build identities attribute to another version says so and gives no mod advice.
    for (const auto& [source, kind] : {std::pair{eawr::checkpoint::source_older_build, "an older"},
                                       std::pair{eawr::checkpoint::source_newer_build, "a newer"},
                                       std::pair{eawr::checkpoint::source_other_version, "a different"}}) {
        error.code = "EAWR-CKP-0103"; error.message = "saved by another build: the rules version differs"; error.source_id = std::string(source);
        const auto versioned = eawr::viewer::saved_game_restore_refusal(error);
        expect(versioned.find(std::string("This save was made by ") + kind + " version of EAWR and cannot be loaded by this version.") == 0
                && versioned.find("Check its mods.") == std::string::npos && versioned.find(error.message) != std::string::npos,
            std::string("a save from ") + kind + " version is refused as such: " + versioned);
    }
    error.source_id.reset();
    error.code = "EAWR-CKP-0110"; error.message = "restored state differs";
    expect(eawr::viewer::saved_game_restore_refusal(error).find("Check its mods.") != std::string::npos,
        "a checkpoint reconstruction failure receives the restore guidance");
    error.code = "EAWR-CKP-0103"; error.message = "the campaign content description differs";
    expect(eawr::viewer::saved_game_restore_refusal(error).find("Check its mods.") == std::string::npos,
        "only the exact content-identity diagnostic gets content guidance");
    error.code = "EAWR-SIM-0501"; error.message = "restored owner start failed"; error.logical_path = "Restored Save";
    const auto start_failure = eawr::viewer::saved_game_restore_refusal(error, eawr::viewer::SavedGameRestoreStage::owner_start);
    expect(start_failure.find("Check its mods.") != std::string::npos && start_failure.find(error.message) != std::string::npos
        && start_failure.find(error.code) != std::string::npos && start_failure.find(*error.logical_path) != std::string::npos,
        "a restored owner start failure retains code, path, cause and restore guidance");
    for (const auto& code : {"EAWR-SIM-0508", "EAWR-PLATFORM-0600"}) {
        error.code = code;
        const auto failure = eawr::viewer::saved_game_restore_refusal(error, eawr::viewer::SavedGameRestoreStage::owner_start);
        expect(failure.find("Check its mods.") == std::string::npos && failure.find(code) != std::string::npos,
            "worker and platform startup refusals keep their actual cause without a mod hint");
    }
    error.code = "EAWR-SIM-0501"; error.message = "invalid saved auto-summary";
    expect(eawr::viewer::saved_game_restore_refusal(error, eawr::viewer::SavedGameRestoreStage::reconstruction).find("Check its mods.") != std::string::npos,
        "saved auto-summary decode failures are reconstruction failures regardless of their original code");
    fs::remove(root / "Mods.eawrsave"); fs::remove(root);
}

} // namespace

// #6128: after a save is restored a guest is not blocked, though only the host ever sees `agreed` (it then has nothing to accept). Waiting for `agreed` on the guest kept
// Accept off for ever ("Waiting for restore agreement"), so no saved co-op game could start.
void checkpoint_guest_is_done_when_its_restore_is_done() {
    namespace net = eawr::net;
    namespace sim = eawr::sim;
    namespace viewer = eawr::viewer;
    net::SaveTransferView guest_done{}; guest_done.total = 100; guest_done.received = 100; guest_done.restored = true; // agreed stays false
    net::SaveTransferView host_waiting = guest_done;                                       // the host has not collected every ack yet
    net::SaveTransferView host_done = guest_done; host_done.agreed = true;
    expect(!viewer::checkpoint_start_blocked(false, false, false, true, guest_done),
        "#6128 a guest whose restore is done is not blocked, although it never sees agreed");
    expect(viewer::checkpoint_start_blocked(true, false, false, true, host_waiting),
        "#6128 the host stays blocked until every guest's restore acknowledgement arrived");
    expect(!viewer::checkpoint_start_blocked(true, false, false, true, host_done), "#6128 the host is free once every guest restored");
    net::SaveTransferView receiving{}; receiving.total = 100; receiving.received = 40;
    expect(viewer::checkpoint_start_blocked(false, false, false, true, receiving), "#6128 a guest still receiving the save is blocked");
    expect(viewer::checkpoint_start_blocked(false, true, false, true, guest_done) && viewer::checkpoint_start_blocked(false, false, true, true, guest_done),
        "#6128 a pending mapping problem or a refusal blocks both seats");
    expect(!viewer::checkpoint_start_blocked(false, false, false, false, receiving), "#6128 a room with no saved game is never blocked");
    sim::galactic::MpRoster roster;
    sim::galactic::Seat seat{}; seat.seat_id = {1}; seat.player = 1; seat.kind = sim::SeatKind::human; seat.active = true;
    roster.seats.push_back(seat);
    const std::vector<net::SetupSeat> bindings{{0, {1}, 1}};
    const std::vector<net::PeerIndex> peers{0};
    const auto guest = viewer::checkpoint_lobby_model(false, true, roster, 90, bindings, peers, 0, guest_done, "", "", "");
    expect(!guest.can_accept && guest.progress == "Save restored; waiting for the host to start",
        "the guest's summary asks for nothing and names what it waits for");
    const auto host = viewer::checkpoint_lobby_model(true, true, roster, 90, bindings, peers, 0, host_waiting, "", "", "");
    expect(!host.can_accept && host.progress == "Waiting for every player to restore the save", "#6128 the host still waits for every guest");
}

// #6121: the host's saved-seat assignment follows the room. A guest who joined after Load Game used to have no entry (its combo
// showed the first saved seat, Apply always refused), so a saved co-op game with two Empire humans could not start.
void checkpoint_bindings_follow_the_room() {
    namespace net = eawr::net;
    namespace sim = eawr::sim;
    const auto human = [](std::uint32_t seat, std::uint32_t player, bool active = true) {
        sim::galactic::Seat row{};
        row.seat_id = {seat}; row.player = player; row.kind = sim::SeatKind::human; row.active = active;
        return row;
    };
    const auto ai = [](std::uint32_t seat, std::uint32_t player) {
        sim::galactic::Seat row{};
        row.seat_id = {seat}; row.player = player; row.kind = sim::SeatKind::ai; row.active = true;
        return row;
    };
    const auto seats_of = [](const std::vector<net::SetupSeat>& bindings) {
        std::vector<std::uint32_t> seats;
        for (const auto& binding : bindings) seats.push_back(binding.seat.value);
        return seats;
    };
    const auto distinct = [](const std::vector<net::SetupSeat>& bindings) {
        std::set<std::uint32_t> seen;
        for (const auto& binding : bindings) if (!seen.insert(binding.seat.value).second) return false;
        return true;
    };
    // The owner's save: two Empire humans (seats 1 and 2, player 1) and a Rebel AI (seat 3).
    sim::galactic::MpRoster owner;
    owner.seats = {human(1, 1), human(2, 1), ai(3, 2)};
    const auto built = eawr::viewer::reconcile_checkpoint_bindings(owner, {}, 2);
    expect(seats_of(built) == std::vector<std::uint32_t>{1, 2} && built[0].peer == 0 && built[1].peer == 1
            && built[0].player == 1 && built[1].player == 1,
        "#6121 two same-faction humans get seats 1 and 2, not seat 1 twice");
    // Load Game pressed with the host alone, the guest joins afterwards.
    const auto alone = eawr::viewer::reconcile_checkpoint_bindings(owner, {}, 1);
    expect(seats_of(alone) == std::vector<std::uint32_t>{1}, "#6121 the host alone holds the first saved seat");
    const auto joined = eawr::viewer::reconcile_checkpoint_bindings(owner, alone, 2);
    expect(seats_of(joined) == std::vector<std::uint32_t>{1, 2} && joined[1].peer == 1 && joined[1].player == 1,
        "#6121 a guest joining after Load Game gets the other saved seat, the host keeps its own");
    // Three and four humans on one faction.
    for (const std::size_t humans : {3U, 4U}) {
        sim::galactic::MpRoster crowd;
        for (std::uint32_t seat = 1; seat <= humans; ++seat) crowd.seats.push_back(human(seat, 1));
        crowd.seats.push_back(ai(static_cast<std::uint32_t>(humans) + 1, 2));
        std::vector<net::SetupSeat> grown;
        for (std::size_t room = 1; room <= humans; ++room) {
            grown = eawr::viewer::reconcile_checkpoint_bindings(crowd, grown, room);
            expect(grown.size() == room && distinct(grown), "#6121 every human has a distinct saved seat as the room fills, "
                + std::to_string(humans) + " on one faction");
        }
        expect(seats_of(grown).size() == humans && seats_of(grown).front() == 1 && seats_of(grown).back() == humans,
            "#6121 all " + std::to_string(humans) + " same-faction humans are mapped");
    }
    // A guest leaves and rejoins after Load Game (two and three same-faction humans): the leaver's seat goes back to the pool and
    // the newcomer gets a distinct one, every step of the way.
    {
        auto room = eawr::viewer::reconcile_checkpoint_bindings(owner, {}, 2);
        room = eawr::viewer::reconcile_checkpoint_bindings(owner, room, 1);
        expect(seats_of(room) == std::vector<std::uint32_t>{1}, "#6121 after the guest leaves the host keeps its seat");
        room = eawr::viewer::reconcile_checkpoint_bindings(owner, room, 2);
        expect(seats_of(room) == std::vector<std::uint32_t>{1, 2} && room[1].peer == 1, "#6121 the rejoining guest gets the free saved seat");
        sim::galactic::MpRoster three;
        three.seats = {human(1, 1), human(2, 1), human(3, 1), ai(4, 2)};
        auto crowd = eawr::viewer::reconcile_checkpoint_bindings(three, {}, 3);
        expect(seats_of(crowd) == std::vector<std::uint32_t>{1, 2, 3}, "#6121 three same-faction humans fill seats 1 2 3");
        // The middle guest leaves: the last guest moves up one place in the room and keeps a distinct seat.
        crowd = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, 2);
        expect(crowd.size() == 2 && distinct(crowd) && crowd[0].seat.value == 1, "#6121 a leaving middle guest leaves distinct seats");
        // A new guest joins the free place; then everyone leaves but the host and two join again.
        crowd = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, 3);
        expect(distinct(crowd) && crowd.size() == 3, "#6121 a guest joining after the leave gets the free seat");
        crowd = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, 1);
        crowd = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, 3);
        expect(distinct(crowd) && crowd.size() == 3 && crowd[0].seat.value == 1,
            "#6121 two guests leaving and two rejoining still map to three distinct saved seats");
    }
    // The host's own choices survive a change of the room: a swap stays a swap, a duplicate is repaired.
    const std::vector<net::SetupSeat> swapped{{0, {2}, 1}, {1, {1}, 1}};
    expect(seats_of(eawr::viewer::reconcile_checkpoint_bindings(owner, swapped, 2)) == std::vector<std::uint32_t>{2, 1},
        "#6121 a host's swapped assignment is kept");
    const std::vector<net::SetupSeat> doubled{{0, {1}, 1}, {1, {1}, 1}};
    const auto repaired = eawr::viewer::reconcile_checkpoint_bindings(owner, doubled, 2);
    expect(seats_of(repaired) == std::vector<std::uint32_t>{1, 2}, "#6121 two peers on one saved seat are repaired to distinct seats");
    expect(seats_of(eawr::viewer::reconcile_checkpoint_bindings(owner, swapped, 1)) == std::vector<std::uint32_t>{2},
        "#6121 when a guest leaves, the remaining peers keep their seats");
    // #6178 F1: a middle guest leaves. The guest behind keeps ITS saved seat; it does not inherit the leaver's.
    {
        sim::galactic::MpRoster three;
        three.seats = {human(1, 1), human(2, 1), human(3, 1), ai(4, 2)};
        const std::vector<net::PeerIndex> before{0, 5, 9}, after{0, 9};
        const auto crowd = eawr::viewer::reconcile_checkpoint_bindings(three, {}, {}, before);
        expect(seats_of(crowd) == std::vector<std::uint32_t>{1, 2, 3}, "#6178 three peers fill seats 1 2 3");
        const auto left = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, before, after);
        expect(seats_of(left) == std::vector<std::uint32_t>{1, 3} && left[1].peer == 1,
            "#6178 when the middle guest leaves, the last guest keeps its own saved seat (3), not the leaver's (2)");
        const auto again = eawr::viewer::reconcile_checkpoint_bindings(three, left, after, {0, 7, 9});
        expect(seats_of(again) == std::vector<std::uint32_t>{1, 2, 3}, "#6178 a newcomer takes the freed seat, the others keep theirs");
        const auto first_leaves = eawr::viewer::reconcile_checkpoint_bindings(three, crowd, before, {5, 9});
        expect(seats_of(first_leaves) == std::vector<std::uint32_t>{2, 3},
            "#6178 the function keeps each remaining peer's seat when the room's first place changes hands (the lobby's first seat is the host and never leaves; this pins the rule itself)");
    }
    // More peers than saved humans: the extra peer stays unassigned (Apply says so), nobody is given a seat twice.
    const auto extra = eawr::viewer::reconcile_checkpoint_bindings(owner, built, 3);
    expect(seats_of(extra) == std::vector<std::uint32_t>{1, 2, 0} && extra[2].peer == 2,
        "#6121 a peer beyond the saved humans stays unassigned");
    expect(extra[2].player == 1, "#7869 a peer beyond the saved humans joins the faction of the first saved human by default");
    {   // #7869: a join the host chose stays with its peer; the join list offers shared factions and, below two sides, playable AI ones.
        const std::vector<net::SetupSeat> chosen{{0, {1}, 1}, {1, {2}, 1}, {2, {0}, 2}};
        const auto kept = eawr::viewer::reconcile_checkpoint_bindings(owner, chosen, 3);
        expect(seats_of(kept) == std::vector<std::uint32_t>{1, 2, 0} && kept[2].player == 2, "#7869 a chosen join is kept");
        // A saved player leaves the room: the joiner behind it takes the freed saved seat, so no saved human is missing.
        const auto after_leave = eawr::viewer::reconcile_checkpoint_bindings(owner, chosen, {0, 1, 2}, {0, 2});
        expect(seats_of(after_leave) == std::vector<std::uint32_t>{1, 2} && after_leave[1].peer == 1 && after_leave[1].player == 1,
            "#7869 when a saved player leaves, a joiner takes its saved seat");
        // The joiner leaves: the saved players keep their seats and nothing else changes.
        const auto joiner_leaves = eawr::viewer::reconcile_checkpoint_bindings(owner, chosen, {0, 1, 2}, {0, 1});
        expect(seats_of(joiner_leaves) == std::vector<std::uint32_t>{1, 2}, "#7869 a leaving joiner drops its extra seat");
        sim::galactic::MpRoster listed = owner;
        sim::galactic::MpRosterPlayer one{}; one.player = 1; one.faction = "Empire";
        sim::galactic::MpRosterPlayer two{}; two.player = 2; two.faction = "Rebel";
        sim::galactic::MpRosterPlayer three{}; three.player = 3; three.faction = "Neutral";
        listed.players = {one, two, three};
        const auto joins = eawr::viewer::checkpoint_join_choices(listed, [](const auto& player) { return player.player != 3; });
        expect(joins.size() == 2 && joins[0].player == 1 && joins[1].player == 2, "#7869 shared and playable AI factions are offered, a non-playable one is not");
        listed.seats = {human(1, 1), human(2, 2), ai(3, 3)};
        listed.seats[0].human_side_id = 1; listed.seats[1].human_side_id = 2;
        const auto sided = eawr::viewer::checkpoint_join_choices(listed, [](const auto&) { return true; });
        expect(sided.size() == 3 && sided[2].player == 3, "#11147 with two human sides saved, a playable AI faction is offered as a third side");
        const auto two_playable = eawr::viewer::checkpoint_join_choices(listed, [](const auto& player) { return player.player != 3; });
        expect(two_playable.size() == 2, "#11147 a faction the campaign does not let a player take is still not offered");
        listed.seats = {human(1, 1), human(2, 1), ai(3, 3)};
        listed.seats[0].human_side_id = 1; listed.seats[1].human_side_id = 1;
        const auto one_side = eawr::viewer::checkpoint_join_choices(listed, [](const auto&) { return true; });
        expect(one_side.size() == 3, "#7869 with one human side saved, a second side may be taken");
        const std::vector<net::PeerIndex> peers_of{0, 1, 2};
        net::SaveTransferView progress{};
        const auto model = eawr::viewer::checkpoint_lobby_model(true, true, listed, 90, chosen, peers_of, 2, progress, "", "", "");
        expect(std::any_of(model.rows.begin(), model.rows.end(), [](const auto& line) { return line == "You join Rebel (the AI hands over this faction)"; }),
            "#7869 the summary names the faction a joining player takes over");
    }
    {   // #7876: a departed saved human seat is offered after the active ones, never required, and a peer beyond the active humans takes it.
        sim::galactic::MpRoster dropped;
        dropped.seats = {human(1, 1), human(2, 1, false), ai(3, 2)};
        const auto only_host = eawr::viewer::reconcile_checkpoint_bindings(dropped, {}, 1);
        expect(seats_of(only_host) == std::vector<std::uint32_t>{1}, "#7876 the active human holds its seat; the departed one is not assigned to it");
        const auto with_guest = eawr::viewer::reconcile_checkpoint_bindings(dropped, only_host, 2);
        expect(seats_of(with_guest) == std::vector<std::uint32_t>{1, 2} && with_guest[1].player == 1,
            "#7876 a second peer takes the departed seat back by default");
        const auto third = eawr::viewer::reconcile_checkpoint_bindings(dropped, with_guest, 3);
        expect(seats_of(third) == std::vector<std::uint32_t>{1, 2, 0}, "#7876 a third peer joins the faction");
        expect(eawr::viewer::checkpoint_humans(dropped).size() == 1 && eawr::viewer::checkpoint_departed(dropped).size() == 1,
            "#7876 one required human, one departed seat");
        const std::vector<net::PeerIndex> peers_of{0, 1};
        net::SaveTransferView progress{};
        const auto model = eawr::viewer::checkpoint_lobby_model(true, true, dropped, 90, with_guest, peers_of, 1, progress, "", "", "");
        expect(std::any_of(model.rows.begin(), model.rows.end(), [](const auto& line) { return line.rfind("You take back seat 2", 0) == 0; }),
            "#7876 the summary says the peer takes the departed seat back");
    }
    // Different factions and an inactive human: saves that already worked map as before.
    sim::galactic::MpRoster mixed;
    mixed.seats = {human(4, 3), human(9, 5), human(12, 5, false), ai(13, 6)};
    const auto mixed_built = eawr::viewer::reconcile_checkpoint_bindings(mixed, {}, 2);
    expect(seats_of(mixed_built) == std::vector<std::uint32_t>{4, 9} && mixed_built[0].player == 3 && mixed_built[1].player == 5,
        "#6121 different-faction saves map in saved order, inactive humans are not assigned");
}

// #9796: the save's seating record seats a returning player on their old seat, and a seat assignment that does not fit the save is
// fitted again, never refused (different players, fewer, more, a seat two players hold, a seat or faction the save cannot take).
void checkpoint_seating_never_refuses() {
    namespace net = eawr::net;
    namespace sim = eawr::sim;
    const auto human = [](std::uint32_t seat, std::uint32_t player, bool active = true) {
        sim::galactic::Seat row{};
        row.seat_id = {seat}; row.player = player; row.kind = sim::SeatKind::human; row.active = active;
        return row;
    };
    const auto ai = [](std::uint32_t seat, std::uint32_t player) {
        sim::galactic::Seat row{};
        row.seat_id = {seat}; row.player = player; row.kind = sim::SeatKind::ai; row.active = true;
        return row;
    };
    const auto player_row = [](std::uint32_t id) {
        sim::galactic::MpRosterPlayer row{}; row.player = id; row.active = true; return row;
    };
    const auto seats_of = [](const std::vector<net::SetupSeat>& bindings) {
        std::vector<std::uint32_t> seats;
        for (const auto& binding : bindings) seats.push_back(binding.seat.value);
        return seats;
    };
    // The event shape: seats 1,2 (Empire, player 2), 3 (Rebel, player 1), 4 (CIS, player 4); seat 6 (CIS) departed; player 3 AI.
    sim::galactic::MpRoster saved;
    saved.seats = {human(1, 2), human(2, 2), human(3, 1), human(4, 4), human(6, 4, false), ai(7, 3)};
    for (const std::uint32_t id : {1U, 2U, 3U, 4U}) saved.players.push_back(player_row(id));
    const eawr::viewer::SavedSeatNames names{{{1}, "Halk66"}, {{2}, "Fordo"}, {{3}, "adaml"}, {{4}, "kingj"}, {{6}, "Marcus"}};
    const auto joins = eawr::viewer::checkpoint_join_choices(saved, [](const auto&) { return false; });
    // (a) the same players, in the room's order of the save: each on their own seat.
    {
        const auto same = eawr::viewer::reconcile_checkpoint_bindings(saved, {}, {}, {0, 1, 2, 3}, {"Halk66", "Fordo", "adaml", "kingj"}, names);
        expect(seats_of(same) == std::vector<std::uint32_t>{1, 2, 3, 4}, "#9796 the same players sit on their saved seats");
    }
    // The same players arrive in another order (Fordo before Halk66, kingj gone, Marcus back): the record, not the order, decides.
    {
        const auto shuffled = eawr::viewer::reconcile_checkpoint_bindings(saved, {}, {}, {0, 1, 2, 3}, {"Fordo", "Marcus", "adaml", "Halk66"}, names);
        expect(seats_of(shuffled) == std::vector<std::uint32_t>{2, 6, 3, 1} && shuffled[1].player == 4,
            "#9796 returning players take their own saved seats whatever the order they join in, the departed seat included");
    }
    // (b) different players: a name the save does not know takes the first free seat, nobody loses a named seat to it.
    {
        const auto strangers = eawr::viewer::reconcile_checkpoint_bindings(saved, {}, {}, {0, 1, 2}, {"Newcomer", "Fordo", "Other"}, names);
        expect(seats_of(strangers)[1] == 2 && seats_of(strangers)[0] == 1 && seats_of(strangers)[2] == 3,
            "#9796 a returning player keeps their seat, strangers take the free seats in saved order");
    }
    // A save without a seating record (made before it existed) fits by order exactly as before.
    {
        const auto old_save = eawr::viewer::reconcile_checkpoint_bindings(saved, {}, {}, {0, 1, 2}, {"Fordo", "Marcus", "adaml"}, {});
        expect(seats_of(old_save) == std::vector<std::uint32_t>{1, 2, 3}, "#9796 no record: the first free saved seats in saved order");
    }
    // Normalizing: a fitting assignment is returned unchanged.
    const auto fitting = eawr::viewer::reconcile_checkpoint_bindings(saved, {}, {}, {0, 1, 2}, {}, {});
    expect(eawr::viewer::normalize_checkpoint_bindings(saved, fitting, 3, joins) == fitting, "#9796 a fitting assignment is not touched");
    // Two players hold one seat: the second takes a free saved seat instead of the refusal.
    {
        auto doubled = fitting; doubled[1] = {1, {1}, 2};
        const auto fixed = eawr::viewer::normalize_checkpoint_bindings(saved, doubled, 3, joins);
        const auto fixed_seats = seats_of(fixed);
        const std::set<std::uint32_t> distinct(fixed_seats.begin(), fixed_seats.end());
        expect(fixed[0].seat.value == 1 && distinct.size() == 3 && fixed[1].seat.value != 0, "#9796 a seat two players hold is given to one, the other takes a free seat");
    }
    // A seat that is not a saved human seat (the AI's seat 7) or a faction that does not match its seat.
    {
        auto bad = fitting; bad[2] = {2, {7}, 3};
        auto wrong_faction = fitting; wrong_faction[0] = {0, {1}, 4};
        for (const auto& request : {bad, wrong_faction}) {
            const auto fixed = eawr::viewer::normalize_checkpoint_bindings(saved, request, 3, joins);
            const auto fixed_seats = seats_of(fixed);
        const std::set<std::uint32_t> distinct(fixed_seats.begin(), fixed_seats.end());
            expect(distinct.size() == 3 && std::none_of(fixed.begin(), fixed.end(), [](const auto& row) { return row.seat.value == 7; }),
                "#9796 a seat or faction the save cannot give is replaced by a free saved seat");
        }
    }
    // (c) fewer: the host alone, and nothing is asked of the missing seats. (d) more: every saved human and two more players join a held faction.
    {
        const auto alone = eawr::viewer::normalize_checkpoint_bindings(saved, {}, 1, joins);
        expect(alone.size() == 1 && alone[0].seat.value == 1, "#9796 the host alone is fitted to the first saved seat");
        const auto crowd = eawr::viewer::normalize_checkpoint_bindings(saved, {}, 7, joins);
        std::set<std::uint32_t> held; std::size_t joining = 0;
        for (const auto& row : crowd) { if (row.seat.value == 0) ++joining; else held.insert(row.seat.value); }
        expect(crowd.size() == 7 && held.size() == 5 && joining == 2 && std::all_of(crowd.begin(), crowd.end(), [](const auto& row) { return row.player != 0; }),
            "#9796 more players than saved humans: the five saved seats (departed one included) are held, the other two join a faction");
    }
    // A join to a faction the save cannot take (here one no player may take) or a peer without an entry never refuses.
    {
        auto third = fitting; third[2] = {2, {}, 3};
        const auto fixed = eawr::viewer::normalize_checkpoint_bindings(saved, third, 3, joins);
        expect(fixed.size() == 3 && (fixed[2].seat.value != 0 || std::any_of(joins.begin(), joins.end(), [&](const auto& join) { return join.player == fixed[2].player; })),
            "#9796 a join the save cannot take is fitted to a free seat or a faction a human may join");
    }
}

void progressive_save_listing() {
    const auto root = fs::temp_directory_path() / "eawr-progressive-save-tests";
    fs::remove_all(root); fs::create_directories(root);
    for (const char* name : {"Alpha", "Bravo", "Charlie"}) {
        std::ofstream out(root / (std::string(name) + ".eawrsave"), std::ios::binary); out << "fixture";
    }
    struct Gate {
        std::promise<void> entered;
        std::promise<void> release;
        std::shared_future<void> ready{release.get_future().share()};
        std::atomic<int> calls{};
        std::mutex mutex;
        std::vector<std::string> order;
    };
    auto gate = std::make_shared<Gate>();
    const auto reader = [gate](std::string_view, std::string_view name) {
        const auto call = gate->calls.fetch_add(1);
        { const std::lock_guard lock(gate->mutex); gate->order.emplace_back(name); }
        if (call == 0) { gate->entered.set_value(); gate->ready.wait(); }
        eawr::platform::LiveSaveSlot slot; slot.name = std::string(name); slot.description = slot.name;
        return eawr::core::Result<eawr::platform::LiveSaveSlot>::success(std::move(slot));
    };
    eawr::viewer::ProgressiveSaveList list(root, reader);
    const auto entered = gate->entered.get_future().wait_for(std::chrono::seconds(5));
    expect(entered == std::future_status::ready, "the metadata worker starts");
    std::uint64_t version{}; const auto first = list.snapshot(version);
    expect(first.size() == 3 && std::all_of(first.begin(), first.end(), [](const auto& row) { return row.pending; }),
        "directory rows are visible while metadata is held");
    std::string chosen = "Alpha";
    { const std::lock_guard lock(gate->mutex); if (!gate->order.empty() && gate->order[0] == chosen) chosen = "Bravo"; }
    list.prioritize(chosen); gate->release.set_value();
    for (int wait = 0; wait < 500 && gate->calls.load() < 3; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    { const std::lock_guard lock(gate->mutex);
      expect(gate->order.size() == 3 && gate->order[1] == chosen, "selection is read next after the in-flight row"); }
    std::vector<eawr::viewer::ProgressiveSaveRow> complete;
    for (int wait = 0; wait < 500; ++wait) {
        complete = list.snapshot(version);
        if (std::none_of(complete.begin(), complete.end(), [](const auto& row) { return row.pending; })) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(complete.size() == first.size() && std::none_of(complete.begin(), complete.end(), [](const auto& row) { return row.pending; }),
        "metadata completes without replacing the rows");
    for (std::size_t i = 0; i < first.size() && i < complete.size(); ++i)
        expect(first[i].slot.name == complete[i].slot.name, "metadata completion preserves row order");
    auto second = std::make_shared<Gate>();
    const auto slow = [second](std::string_view, std::string_view name) {
        second->entered.set_value(); second->ready.wait();
        eawr::platform::LiveSaveSlot slot; slot.name = std::string(name);
        return eawr::core::Result<eawr::platform::LiveSaveSlot>::success(std::move(slot));
    };
    auto closing = std::make_unique<eawr::viewer::ProgressiveSaveList>(root, slow);
    expect(second->entered.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready,
        "the cancellable reader starts");
    auto closed = std::async(std::launch::async, [reader = std::move(closing)]() mutable { reader.reset(); });
    const bool returned = closed.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    second->release.set_value(); closed.wait();
    expect(returned, "closing does not wait for an in-flight metadata read");
    fs::remove_all(root);
}

// Cancelling a progressive list does not wait for its metadata read, so its detached worker can still have the save
// open, and Windows refuses to remove an open file. Retry until the worker has closed it.
bool remove_when_closed(const fs::path& path) {
    for (int wait = 0; wait < 500; ++wait) {
        std::error_code error;
        fs::remove_all(path, error);
        if (!error) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void progressive_delete_across_reopen() {
    const auto root = fs::temp_directory_path() / "eawr-progressive-reopen-tests";
    fs::remove_all(root); fs::create_directories(root);
    for (const bool during_fill : {false, true}) {
        { std::ofstream out(root / "Slot.eawrsave"); out << "fixture"; }
        auto entered = std::make_shared<std::promise<void>>();
        auto release = std::make_shared<std::promise<void>>();
        auto ready = release->get_future().share();
        auto reader = [entered, ready, during_fill](std::string_view, std::string_view name) {
            entered->set_value();
            if (during_fill) ready.wait();
            eawr::platform::LiveSaveSlot slot; slot.name = std::string(name);
            return eawr::core::Result<eawr::platform::LiveSaveSlot>::success(std::move(slot));
        };
        // The original front-end store remains alive in its pending deletion worker.
        auto original = std::make_shared<eawr::viewer::ProgressiveDirectorySavedGameStore>(
            root, eawr::viewer::local_saved_game_clock(), eawr::viewer::SavedGameFilter::all);
        std::promise<void> delete_gate;
        auto delete_ready = delete_gate.get_future().share();
        auto deletion = std::async(std::launch::async, [original, delete_ready] {
            delete_ready.wait(); return original->erase("Slot");
        });
        original.reset(); // Closing the menu leaves only the pending deletion holding its store.
        // Reopened front-end and in-game listings both see the pre-delete directory snapshot.
        eawr::viewer::ProgressiveDirectorySavedGameStore reopened(root, eawr::viewer::local_saved_game_clock(),
            eawr::viewer::SavedGameFilter::all);
        eawr::viewer::ProgressiveSaveList in_game(root, reader);
        expect(entered->get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "reopened in-game listing begins its fill");
        std::uint64_t version{};
        expect(reopened.list().entries.size() == 1 && in_game.snapshot(version).size() == 1,
            "reopened lists initially contain the pending deletion");
        delete_gate.set_value();
        expect(deletion.get() == eawr::presentation::ui::DeleteResult::deleted, "pending deletion succeeds");
        const auto deleted_version = in_game.version();
        release->set_value();
        if (during_fill) {
            for (int wait = 0; wait < 500 && in_game.version() == deleted_version; ++wait)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            expect(in_game.version() > deleted_version, "the held metadata read publishes after deletion");
        }
        expect(reopened.poll() && reopened.list().entries.empty() && in_game.snapshot(version).empty(),
            "deletion removes the row from both reopened lists during or after fill");
        in_game.cancel();
    }
    for (const int replacement_case : {0, 1, 2}) {
        write_file(root / "Slot.eawrsave", checkpoint_bytes(90, cp::flag_galaxy));
        fs::last_write_time(root / "Slot.eawrsave", fs::file_time_type::clock::now() - std::chrono::hours(1));
        auto entered = std::make_shared<std::atomic<int>>(0);
        auto release = std::make_shared<std::promise<void>>();
        auto ready = release->get_future().share();
        const auto reader = [entered, ready, replacement_case](std::string_view directory, std::string_view name) {
            ++*entered;
            if (replacement_case != 0) ready.wait();
            return eawr::platform::read_save_slot(directory, name);
        };
        eawr::viewer::ProgressiveDirectorySavedGameStore front(root, eawr::viewer::local_saved_game_clock(),
            eawr::viewer::SavedGameFilter::all, reader);
        eawr::viewer::ProgressiveSaveList in_game(root, reader);
        for (int wait = 0; wait < 500 && entered->load() < 2; ++wait)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        expect(entered->load() == 2, "both old listings start reading");
        if (replacement_case == 0) {
            std::uint64_t version{};
            for (int wait = 0; wait < 500 && (in_game.snapshot(version)[0].pending
                || front.list().entries[0].problem == "Reading save metadata."); ++wait)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            expect(!in_game.snapshot(version)[0].pending
                && front.list().entries[0].problem != "Reading save metadata.",
                "both old rows finish before replacement");
        }
        expect(remove_when_closed(root / "Slot.eawrsave"), "the old save can be removed before its replacement");
        if (replacement_case == 2) {
            release->set_value();
            std::uint64_t version{};
            for (int wait = 0; wait < 500 && (!in_game.snapshot(version).empty() || !front.list().entries.empty()); ++wait)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            expect(in_game.snapshot(version).empty() && front.list().entries.empty(),
                "missing files invalidate both in-flight rows before replacement");
        }
        write_file(root / "Slot.eawrsave", checkpoint_bytes(120, cp::flag_galaxy));
        eawr::viewer::ProgressiveSaveList replacement(root);
        eawr::viewer::ProgressiveSaveList::notify_deleted(root, "Slot");
        if (replacement_case != 2) release->set_value();
        std::uint64_t version{};
        expect(front.list().entries.empty() && in_game.snapshot(version).empty(),
            "replacement invalidates older front-end and in-game rows");
        expect(replacement.snapshot(version).size() == 1, "replacement snapshot survives the late notification");
        front.cancel(); in_game.cancel(); replacement.cancel();
    }
    { std::ofstream out(root / "Slot.eawrsave"); out << "replacement"; }
    eawr::viewer::ProgressiveSaveList replacement(root);
    eawr::viewer::ProgressiveSaveList::notify_deleted(root, "Slot");
    std::uint64_t version{};
    expect(replacement.snapshot(version).size() == 1, "a replacement save is not removed by a late notification");
    replacement.cancel();
    expect(remove_when_closed(root), "the test's save directory can be removed");
}

// Optional read-only timing harness for the same store paths used by the menus.
int measure_save_list(const fs::path& directory) {
    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](const auto start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    std::cout << "run,baseline_list_ms,directory_rows_ms,all_slots_ms,rows,errors\n";
    for (int run = 0; run < 3; ++run) {
        auto start = Clock::now();
        const eawr::viewer::DirectorySavedGameStore baseline(directory, eawr::viewer::local_saved_game_clock(), false);
        const auto old = baseline.list();
        const auto old_ms = elapsed(start);
        start = Clock::now();
        eawr::viewer::ProgressiveDirectorySavedGameStore current(directory, eawr::viewer::local_saved_game_clock(),
            eawr::viewer::SavedGameFilter::all);
        auto listing = current.list();
        const auto rows_ms = elapsed(start);
        if (!old.problem.empty() || !listing.problem.empty()) return 1;
        for (;;) {
            if (std::none_of(listing.entries.begin(), listing.entries.end(), [](const auto& row) {
                return row.problem == "Reading save metadata.";
            })) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (current.poll()) listing = current.list();
        }
        const auto complete_ms = elapsed(start);
        const auto errors = std::count_if(listing.entries.begin(), listing.entries.end(), [](const auto& row) { return !row.playable; });
        std::cout << run + 1 << ',' << old_ms << ',' << rows_ms << ',' << complete_ms << ','
                  << listing.entries.size() << ',' << errors << '\n';
    }
    return 0;
}

void lobby_mod_display_names() {
    namespace mods = eawr::mods;
    mods::DescriptionEntry entry{};
    entry.kind = mods::DescriptionKeyKind::workshop;
    entry.key = "workshop:123";
    entry.name = "Workshop item 123";
    const auto launcher = mods::parse_launcher_mod_names(R"({"version":1,"names":{"123":"Launcher name"}})");
    const auto lookup = [&](const std::string& key) { return mods::resolve_display_name(key, "Modinfo name", launcher, "Folder"); };
    expect(eawr::viewer::lobby_mod_name(entry, lookup) == "Modinfo name [123]", "lobby prefers modinfo");
    const auto launched = [&](const std::string& key) { return mods::resolve_display_name(key, "", launcher, "Folder"); };
    expect(eawr::viewer::lobby_mod_name(entry, launched) == "Launcher name [123]", "lobby uses launcher name");
    entry.key = "mods:local";
    const auto folder = [&](const std::string& key) { return mods::resolve_display_name(key, "", {}, "Folder name"); };
    expect(eawr::viewer::lobby_mod_name(entry, folder) == "Folder name", "lobby uses folder name");
    entry.key = "workshop:123";
    expect(eawr::viewer::lobby_mod_name(entry) == "123", "lobby falls back to the id");
    auto other = entry; other.key = "workshop:456"; other.name = "Workshop item 456";
    const mods::ModDescription host{true, {entry, other}};
    const mods::ModDescription guest{true, {other, entry}};
    const auto names = [&](const std::string& key) { return key == entry.key ? std::string("First") : std::string("Second"); };
    const auto text = eawr::viewer::mod_mismatch_message(host, guest, names);
    expect(text.find("Host order: First [123], Second [456]") != std::string::npos && text.find("Your order: Second [456], First [123]") != std::string::npos,
        "host and guest order lines use resolved names");
    auto saved_entry = entry;
    const auto row = [&](const std::string& id) {
        auto value = saved_entry; value.key = "workshop:" + id; value.name = "Workshop item " + id; return value;
    };
    auto info = row("42");
    const mods::ModDescription saved{true, {row("3229239424"), row("2794270450"), row("1770851727"), info}};
    const auto names_file = mods::parse_launcher_mod_names(
        R"({"version":1,"names":{"3229239424":"Leaf","2794270450":"Parent","1770851727":"Base","42":"Launcher override"}})");
    const auto resolve = [&](const std::string& key, const bool with_launcher) {
        return mods::resolve_display_name(key, key == "workshop:42" ? "Modinfo title" : "",
            with_launcher ? names_file : std::map<std::string, std::string>{}, "");
    };
    for (const bool with_launcher : {false, true}) {
        const auto local_names = [&](const std::string& key) { return resolve(key, with_launcher); };
        const auto overview = eawr::viewer::saved_game_mod_details(saved, saved, local_names);
        expect(overview.find(with_launcher ? "- Leaf [3229239424] (installed)\n- Parent [2794270450] (installed)\n- Base [1770851727] (installed)"
                                          : "- 3229239424 (installed)\n- 2794270450 (installed)\n- 1770851727 (installed)") != std::string::npos
            && overview.find("- Modinfo title [42] (installed)") != std::string::npos,
            "saved overview uses local names, or Workshop ids when no title is available");
        const auto orders = eawr::viewer::mod_mismatch_message(saved, {true, {info, saved.entries[0], saved.entries[1], saved.entries[2]}}, local_names);
        expect(orders.find(with_launcher ? "Host order: Leaf [3229239424], Parent [2794270450], Base [1770851727], Modinfo title [42]"
                                        : "Host order: 3229239424, 2794270450, 1770851727, Modinfo title [42]") != std::string::npos
            && orders.find(with_launcher ? "Your order: Modinfo title [42], Leaf [3229239424], Parent [2794270450], Base [1770851727]"
                                         : "Your order: Modinfo title [42], 3229239424, 2794270450, 1770851727") != std::string::npos,
            "host and guest order lines use the same local lookup");
    }
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--measure-save-list") return measure_save_list(fs::path(argv[2]));
    checkpoint_screen_reconciles_by_peer();
    progressive_save_listing();
    progressive_delete_across_reopen();
    row_order_and_columns();
    unreadable_and_undated();
    list_limit();
    names_rule();
    fixture_layout();
    directory_store();
    unicode_directory();
    save_is_flushed();
    campaign_admission();
    checked_listing_parses_once();
    checkpoint_screen_models();
    checkpoint_bindings_follow_the_room();
    checkpoint_seating_never_refuses();
    checkpoint_guest_is_done_when_its_restore_is_done();
    checkpoint_worker_keeps_frames_responsive();
    checkpoint_restore_orchestration();
    checkpoint_listing_is_bounded_and_abandonable();
    checkpoint_panel_text_is_plain_for_the_computer_player_state();
    load_list_layer_is_above_the_lobby();
    checkpoint_apply_uses_background_restore();
    saved_mod_details();
    mod_display_name_order();
    workshop_cache_names();
    lobby_mod_display_names();
    singleplayer_mod_block();
    saved_mod_load_review();
    load_refusal_reasons();
    names_only_listing();
    concurrent_repository_access();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " saved game contract(s) failed\n";
        return 1;
    }
    std::cout << "saved game contracts passed\n";
    return 0;
}
