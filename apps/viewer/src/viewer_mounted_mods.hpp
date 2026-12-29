#pragma once
// The description of the mods this process mounted, for the galactic save header (GalacticMode::Options::mounted_mods).
// Records are discovered once (prime), the content digests are requested then so they are ready by save time, and every
// save/load operation copies the current cached description. Nothing here waits for hashing: a digest that is not ready stays null.
#include "eawr/core/abandoned_work.hpp"
#include "eawr/mods/content_digest.hpp"
#include "eawr/mods/digest_progress.hpp"
#include "eawr/mods/display_names.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/mods/steam/library_folders.hpp"
#include "eawr/mods/steam/paths.hpp"
#include "shutdown_trace.hpp"
#include "viewer_load_notes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace mounted_mods_detail {
struct State {
    std::mutex mutex; // guards the fields below; never held across discovery or hashing
    bool primed = false;
    bool discovered = false; // records are filled (the background discovery finished)
    mods::Profile profile; // immutable mounted layers, read without Godot on service threads
    std::thread worker;
    std::vector<mods::ModRecord> records;
    std::map<std::string, std::string> installed_names; // every installed mod's title by key, for the Load Game rows
    std::shared_ptr<mods::ContentDigests> digests;
    std::optional<mods::ModDescription> final_description; // set once every digest is settled
};
inline State& state() { static State s; return s; }
// The names the launcher resolved for the mods it mounted (--eawr-mod-names-file <path>); empty without the flag.
// Reads Godot settings: call on the main thread only.
inline std::map<std::string, std::string> launcher_mod_names() {
    const auto args = godot::OS::get_singleton()->get_cmdline_user_args();
    for (int i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != godot::String(std::string(mods::launcher_mod_names_flag).c_str())) continue;
        const auto value = godot::String(args[i + 1]).utf8();
        auto names = mods::read_launcher_mod_names_file(std::string(value.get_data(), static_cast<std::size_t>(value.length())));
        // A missing, bad or oversized file never fails the launch: the names come from the mods themselves instead.
        if (names.empty())
            godot::UtilityFunctions::print("EAWR: --eawr-mod-names-file ignored (missing, not a version 1 names file, or larger than 64 KiB)");
        return names;
    }
    return {};
}
// The mod manager's Workshop title cache (its user data sits beside this app's: .../EAWR Mods/mods/workshop-cache.json),
// a fallback behind the launcher's names file. Reads Godot settings: call on the main thread only.
inline std::filesystem::path workshop_cache_path() {
    const auto root = godot::ProjectSettings::get_singleton()->globalize_path("user://").utf8();
    auto user = mods::steam::path_from_utf8(std::string(root.get_data(), static_cast<std::size_t>(root.length())));
    if (user.empty()) return {};
    if (!user.has_filename()) user = user.parent_path(); // "user://" globalizes with a trailing separator
    return user.parent_path() / "EAWR Mods" / "mods" / "workshop-cache.json";
}
// Reads Godot settings: call on the main thread only.
inline mods::ContentDigestOptions digest_options() {
    mods::ContentDigestOptions options;
    const auto root = godot::ProjectSettings::get_singleton()->globalize_path("user://").utf8();
    const auto user = ViewerPath{std::string(root.get_data(), static_cast<std::size_t>(root.length()))}.native();
    if (!user.empty()) {
        auto folder = user / "mods" / "cache" / "content";
        const auto args = godot::OS::get_singleton()->get_cmdline_user_args();
        for (int i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == godot::String("--eawr-digest-cache")) {
                const auto value = godot::String(args[i + 1]).utf8();
                folder = ViewerPath{std::string(value.get_data(), static_cast<std::size_t>(value.length()))}.native();
                break;
            }
        }
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (!ec) options.cache_folder = std::move(folder);
    }
    return options;
}
// Runs on the worker thread without touching Godot; the lock is taken only to commit the result.
inline void discover_mounted(const std::filesystem::path& game_root, const mods::Profile& profile,
                             mods::ContentDigestOptions digest_opts,
                             const std::map<std::string, std::string>& launcher_names = {}) {
    std::vector<mods::ModRecord> found;
    std::shared_ptr<mods::ContentDigests> digests;
    std::map<std::string, std::string> names;
    {
        mods::DiscoveryInput input;
        if (!game_root.empty()) {
            input.mods_folder = mods::game_folders(game_root).expansion / "Mods";
            for (auto parent = game_root; !parent.empty() && parent != parent.parent_path(); parent = parent.parent_path())
                if (mods::steam::lower_ascii(mods::steam::path_to_utf8(parent.filename())) == "steamapps") {
                    input.steam_roots.push_back(parent.parent_path()); break;
                }
        }
        for (const auto& root : mods::native_profile_steam_reader().roots()) mods::steam::add_library(input.steam_roots, root);
        for (const auto& layer : profile.layers) input.manual_folders.push_back(mods::steam::path_from_utf8(layer.root));
        auto catalog = mods::discover(input);
        mods::read_mod_metadata(catalog);
        if (!profile.layers.empty()) digests = std::make_shared<mods::ContentDigests>(std::move(digest_opts));
        for (const auto& record : catalog.records)
            if (!record.key.empty())
                if (auto name = mods::resolve_display_name(record.key,
                        record.metadata.member("modinfo") ? record.name : std::string{}, launcher_names,
                        mods::steam::path_to_utf8(mods::steam::path_from_utf8(record.root).filename())); !name.empty())
                    names.emplace(record.key, std::move(name));
        // An installed Workshop mod no name source knows still counts as installed (its id stands in), so a save row for it
        // reads "installed, not enabled" and never "not installed" (#10337).
        for (const auto& record : catalog.records)
            if (record.key.rfind("workshop:", 0) == 0 && record.has_data) names.emplace(record.key, record.key.substr(9));
        for (const auto& layer : profile.layers) {
            // Only the mounted layers are hashed; apply(request=true) queues the background job and returns at once.
            if (digests) if (const auto* record = mods::find_chain_record(catalog.records, layer.key)) {
                auto copy = *record;
                digests->apply(copy, true);
                found.push_back(std::move(copy));
            }
        }
    }
    auto& s = state();
    std::lock_guard lock(s.mutex);
    s.records = std::move(found);
    s.installed_names = std::move(names);
    s.digests = std::move(digests);
    s.discovered = true; // also after a failed or empty discovery: the description is then explicitly incomplete
}
} // namespace mounted_mods_detail

// Starts the discovery of the mounted layers' records and requests their content digests on a background thread so
// the menu load does not wait for the folder walk. Call once on the main thread after mount resolution; later calls
// do nothing.
inline void prime_mounted_mods(const std::filesystem::path& game_root) {
    auto& s = mounted_mods_detail::state();
    std::lock_guard lock(s.mutex);
    if (s.primed) return;
    s.primed = true;
    mods::Profile profile = viewer_load_note_context().profile; // Godot state is read here, not on the worker
    s.profile = profile;
    auto options = mounted_mods_detail::digest_options();
    auto launcher_names = mounted_mods_detail::launcher_mod_names();
    auto cache_path = mounted_mods_detail::workshop_cache_path();
    s.worker = std::thread([game_root, profile = std::move(profile), options = std::move(options), launcher_names = std::move(launcher_names), cache_path = std::move(cache_path)]() mutable {
        // Behind the launcher's names (they win): the manager's cached Workshop titles; a missing file is fine.
        if (!cache_path.empty()) for (auto& [key, name] : mods::read_workshop_cache_file(mods::steam::path_to_utf8(cache_path))) launcher_names.emplace(key, std::move(name));
        mounted_mods_detail::discover_mounted(game_root, profile, std::move(options), launcher_names);
    });
}

// Ends the discovery thread and the digest jobs. Call from the viewer host's destructor, before Godot teardown.
// #10067: a quit does not wait long for mod files. The digest job reads them at background priority, and joining it held
// the process for minutes; discovery reads them too. Each gets two seconds; work still running then is left to run and
// the extension's shutdown ends the process. The digest keeps the partial results it already saved.
inline constexpr std::chrono::seconds mounted_mods_quit_wait{2};
inline void shutdown_mounted_mods() {
    auto& s = mounted_mods_detail::state();
    std::thread worker;
    std::shared_ptr<mods::ContentDigests> digests;
    {
        std::lock_guard lock(s.mutex);
        worker = std::move(s.worker);
    }
    // The marks say where a stalled quit stops: the discovery thread, then the digest thread.
    shutdown_trace::mark("mounted mods: joining the discovery thread");
    if (worker.joinable()) {
        const auto deadline = std::chrono::steady_clock::now() + mounted_mods_quit_wait;
        const auto discovered = [&s] { std::lock_guard lock(s.mutex); return s.discovered; };
        while (!discovered() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (discovered()) {
            worker.join();
        } else {
            worker.detach();   // it writes only to the process-lifetime state above
            core::AbandonedWork::note();
            shutdown_trace::mark("mounted mods: discovery left running");
        }
    }
    {
        std::lock_guard lock(s.mutex);
        digests = std::move(s.digests);
    }
    shutdown_trace::mark("mounted mods: stopping the digest jobs");
    if (digests && !digests->cancel_and_wait(mounted_mods_quit_wait)) {
        core::AbandonedWork::keep(std::move(digests));
        shutdown_trace::mark("mounted mods: digest job left running");
    }
    digests.reset(); // an idle ContentDigests joins its threads at once
    shutdown_trace::mark("mounted mods: stopped");
}

// Title of an installed mod by key; empty when it is not installed, its title is unknown or discovery has not finished.
[[nodiscard]] inline std::string installed_mod_name(const std::string& key) {
    auto& s = mounted_mods_detail::state();
    std::lock_guard lock(s.mutex);
    const auto found = s.installed_names.find(key);
    return found == s.installed_names.end() ? std::string{} : found->second;
}

// One function for every GalacticMode::Options construction site. Cheap: re-reads digest state without touching files,
// and never waits for the discovery thread (not finished yet -> an explicitly incomplete description).
[[nodiscard]] inline std::optional<mods::ModDescription> mounted_mod_description() {
    auto& s = mounted_mods_detail::state();
    std::lock_guard lock(s.mutex);
    const auto& profile = s.profile;
    if (s.final_description) return s.final_description;
    if (!s.discovered) return mods::describe_mounted_profile(profile, {});
    bool settled = true;
    if (s.digests) for (auto& record : s.records) {
        if (record.content.state == mods::ContentDigestState::ready) continue;
        record.content = s.digests->lookup(record, false);
        if (record.content.state == mods::ContentDigestState::pending) settled = false;
    }
    auto description = mods::describe_mounted_profile(profile, s.records);
    if (settled) {
        s.final_description = description;
        // One line per layer when the last digest settles: what this process read itself against what it took from the
        // partial results another process (the mods service) left in the cache folder.
        if (s.digests) for (const auto& record : s.records) {
            const auto stats = s.digests->stats(record.key);
            if (!stats.known) continue;
            godot::UtilityFunctions::print(godot::String::utf8(("EAWR mod digest [" + record.key + "]: files " + std::to_string(stats.files_total)
                + " hashed " + std::to_string(stats.files_hashed) + " reused " + std::to_string(stats.files_reused) + " adopted "
                + std::to_string(stats.files_adopted) + " bytes_read " + std::to_string(stats.bytes_read) + " of " + std::to_string(stats.bytes_total)
                + " media " + stats.media + " workers " + std::to_string(stats.workers)
                + (stats.adopted ? " (whole digest adopted)" : "")).c_str()));
        }
    }
    return description;
}
// Recheck asynchronous digests on the main thread without waiting for disk I/O.
[[nodiscard]] inline bool mounted_mods_ready() {
    static_cast<void>(mounted_mod_description());
    auto& s = mounted_mods_detail::state();
    std::lock_guard lock(s.mutex);
    return s.final_description.has_value();
}
// How far the content digests of the mounted layers are: files hashed so far of the files in all the trees (0, 0 while the
// discovery thread has not finished), and the bytes read, which also move inside one large file. Cheap like mounted_mods_ready():
// memory only, no mod file is read.
struct MountedModProgress { std::uint64_t files_done = 0, files_total = 0, bytes_done = 0; };
[[nodiscard]] inline MountedModProgress mounted_mods_progress() {
    auto& s = mounted_mods_detail::state();
    std::lock_guard lock(s.mutex);
    MountedModProgress total;
    if (!s.discovered || !s.digests) return total;
    for (const auto& record : s.records) {
        total.files_total += record.fingerprint.tree_files;
        const bool ready = record.content.state == mods::ContentDigestState::ready;
        const auto progress = ready ? record.content : s.digests->progress(record.key);
        total.files_done += ready ? record.fingerprint.tree_files : std::min(progress.files, record.fingerprint.tree_files);
        total.bytes_done += progress.bytes;
    }
    return total;
}
// #9009: the regular log line while the mounted mods are hashed, and one at the end. Call every frame on the main thread: it looks
// once a second and stops looking after the last line. The hashing threads only keep their counters; the line is written here,
// with no lock held.
inline void log_mounted_mods_progress() {
    static mods::DigestProgressLog log;
    static std::chrono::steady_clock::time_point next_look{};
    if (log.finished()) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_look) return;
    next_look = now + std::chrono::seconds(1);
    mods::DigestProgress progress;
    {
        auto& s = mounted_mods_detail::state();
        std::lock_guard lock(s.mutex);
        if (!s.discovered || !s.digests) return;
        progress = mods::digest_progress(*s.digests, s.records, now);
    }
    if (const auto line = log.step(now, progress)) godot::UtilityFunctions::print(godot::String::utf8(("EAWR " + *line).c_str()));
}
} // namespace eawr::presentation::godot_backend
