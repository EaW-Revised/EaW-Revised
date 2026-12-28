#include "eawr/platform/load_notes.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/build_identity.hpp"
#include <algorithm>
#include <ctime>

namespace eawr::platform {
namespace {
// A session id names a file: keep it to portable characters and a bounded length.
std::string file_component(const std::string& session_id) {
    std::string name = session_id.substr(0, 64);
    for (char& c : name) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!plain) c = '_';
    }
    if (name.empty() || name == "." || name == "..") name = "session";
    return name;
}
} // namespace

// Keeps the newest sessions (the id starts with its UTC start time, so name order is time order). Only a complete listing
// is pruned: a status error while reading it (or an unreadable folder) skips the prune and deletes nothing.
void prune_load_note_sessions(const core::VerifiedFolder& folder, const std::filesystem::path& keep,
                              const SessionStatusFault fault) {
    std::vector<core::VerifiedFolder::Entry> entries;
    if (folder.list(entries)) return;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : entries) {
        if (entry.name.extension() != ".json") continue;
        if (fault != nullptr && fault(folder.path() / entry.name)) return;
        if (entry.regular) files.push_back(entry.name);
    }
    if (files.size() <= kept_load_note_sessions) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.string() < b.string(); });
    for (std::size_t i = 0; i + kept_load_note_sessions < files.size(); ++i) {
        if (files[i] != keep) static_cast<void>(folder.erase(files[i]));
    }
}

std::filesystem::path load_notes_path(const std::filesystem::path& user_data, const core::LoadNoteHeader& header) {
    const auto key = header.profile_id.value_or("chain:" + header.chain_fingerprint);
    const auto digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()));
    return user_data / "mods/cache/loadcheck" / ("last-" + digest) / "load-notes.json";
}
std::filesystem::path load_notes_session_path(const std::filesystem::path& user_data, const core::LoadNoteHeader& header) {
    if (header.session_id.empty()) return {};
    return load_notes_path(user_data, header).parent_path() / "s" / (file_component(header.session_id) + ".json");
}
core::LoadNoteHeader stamp_load_note_header(core::LoadNoteHeader header) {
    if (header.game_version.empty()) header.game_version = core::build_identity();
    if (header.session_id.empty()) header.session_id = core::degradation::session_id();
    if (header.written_at.empty()) {
        const auto now = std::time(nullptr);
        std::tm utc{};
#ifdef _WIN32
        gmtime_s(&utc, &now);
#else
        gmtime_r(&now, &utc);
#endif
        char stamp[32]{};
        if (std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc)) header.written_at = stamp;
    }
    return header;
}
PublishReport write_load_notes(const std::filesystem::path& user_data,
    const core::LoadNoteHeader& header, std::span<const core::LoadNote> notes) {
    if (user_data.empty()) return {.failure = PublishIssue{"", "empty load-note user-data root"}, .leftovers = {}};
    using core::VerifiedFolder;
    const auto stamped = stamp_load_note_header(header);
    const auto target = load_notes_path(user_data, stamped);
    const auto session_file = load_notes_session_path(user_data, stamped);
    // Diagnostics may not follow a user-data link into mounted content. The root itself is the application's root; every
    // level below it is entered without following links and then held, so a later swap cannot redirect a write.
    const auto refusal = [](const std::error_code& error) {
        return error == VerifiedFolder::redirected() ? std::string("load-note output path is a symlink")
                                                     : "cannot create load-note session directory: " + error.message();
    };
    std::error_code error;
    const auto profile_folder = target.parent_path().filename().string();
    const auto directory = VerifiedFolder::enter(user_data, {"mods", "cache", "loadcheck", profile_folder},
        VerifiedFolder::Missing::create, error);
    if (!directory) return {.failure = PublishIssue{"", refusal(error)}, .leftovers = {}};
    const auto text = core::load_notes_json(notes, stamped);
    const auto utf8 = [](const std::filesystem::path& path) {
        const auto encoded = path.u8string();
        return std::string(encoded.begin(), encoded.end());
    };
    // The profile's load-notes.json first: it is what the mods service and the launcher read. The per-session copy follows
    // on its own, whether or not the main file was written; whatever is wrong with it is listed in `leftovers` (nothing is
    // left behind by it) and is never the call's failure.
    PublishReport report;
    if (const auto failed = directory->replace(target.filename(), text))
        report.failure = PublishIssue{utf8(target), "could not publish load notes: " + failed.message()};
    if (session_file.empty()) return report;
    const auto sessions = directory->child("s", VerifiedFolder::Missing::create, error);
    if (!sessions) {
        report.leftovers.push_back({"", "load notes (session): " + refusal(error)});
        return report;
    }
    if (const auto failed = sessions->replace(session_file.filename(), text)) {
        report.leftovers.push_back({utf8(session_file), "could not publish load notes (session): " + failed.message()});
        return report;
    }
    prune_load_note_sessions(*sessions, session_file.filename());
    return report;
}
} // namespace eawr::platform
