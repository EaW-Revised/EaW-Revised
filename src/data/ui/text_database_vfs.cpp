// The mounted-filesystem entry points of the text database. Apart from text_database.cpp so that a program without a
// VFS (the mods service) can decode a .dat from bytes with the same reader.
#include "eawr/data/ui/text_database.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::data::ui {
namespace {
constexpr std::size_t text_list_max_bytes = 16U * 1024U * 1024U;

// The name a language has in its text lists' path.
std::string folded_language(const std::string_view language) {
    std::string folded(language);
    std::transform(folded.begin(), folded.end(), folded.begin(),
                   [](const char value) { return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value; });
    return folded;
}

// The lists of one language, the strongest layer first; a refusal when no layer has one.
core::Result<std::vector<vfs::AssetRecord>> text_lists(const vfs::Vfs& filesystem, const std::string_view language) {
    return filesystem.candidates(std::string(text_list_folder) + std::string(language) + ".txt");
}

// The lists of one language from the weakest layer to the strongest, so a stronger one replaces the text of a weaker one.
std::map<std::string, std::u16string, std::less<>> layered_texts(const vfs::Vfs& filesystem, const std::string_view language,
                                                                std::vector<core::Diagnostic>& diagnostics) {
    std::map<std::string, std::u16string, std::less<>> result;
    std::map<std::string, std::string, std::less<>> set_by;
    auto lists = text_lists(filesystem, language);
    if (!lists) return result;
    for (auto record = lists.value().rbegin(); record != lists.value().rend(); ++record) {
        const auto source = assets::source_from(*record);
        const auto problem = [&](core::Diagnostic diagnostic) {
            diagnostic.source_id = record->source_id;
            core::degradation::record(diagnostic_codes::text_list_line,
                core::degradation::source_for_session_layer(record->layer_id), record->canonical_path, diagnostic.message);
            diagnostics.push_back(std::move(diagnostic));
        };
        core::Diagnostic failed;
        failed.code = std::string(diagnostic_codes::text_list_line);
        failed.severity = core::Severity::warning;
        failed.logical_path = record->canonical_path;
        if (record->size > text_list_max_bytes) {
            failed.message = "the text list is larger than 16 MiB and is skipped";
            problem(std::move(failed));
            continue;
        }
        const auto bytes = filesystem.open(*record);
        if (!bytes) {
            failed.message = "the text list cannot be read and is skipped: " + bytes.error().message;
            problem(std::move(failed));
            continue;
        }
        auto list = read_text_list({reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()}, source);
        for (auto& diagnostic : list.diagnostics) problem(std::move(diagnostic));
        for (auto& [key, value] : list.texts) {
            const auto [owner, first] = set_by.try_emplace(key, record->layer_id);
            if (!first && result.at(key) != value) {
                core::Diagnostic note = failed;
                note.code = std::string(diagnostic_codes::text_list_replaced);
                note.severity = core::Severity::info;
                note.message = "'" + key + "': the text of " + record->layer_id + " replaces the one of " + owner->second;
                diagnostics.push_back(std::move(note));
            }
            owner->second = record->layer_id;
            result.insert_or_assign(key, std::move(value));
        }
    }
    return result;
}

// ML-43: the installed language to read when `requested` has no file: English, else the first other one. FoC goes on in
// the order of its own language list, which is unverified here; the alphabet stands in for it.
std::optional<std::string> installed_language(const vfs::Vfs& filesystem, const std::string_view requested) {
    constexpr std::string_view prefix = "data/text/mastertextfile_";
    constexpr std::string_view extension = ".dat";
    const auto files = filesystem.enumerate("data/text", extension);
    if (!files) return std::nullopt;
    std::optional<std::string> found;
    for (const auto& record : files.value()) {
        const auto path = folded_language(record.canonical_path);
        if (!path.starts_with(prefix) || !path.ends_with(extension) || path.size() <= prefix.size() + extension.size()) continue;
        const auto language = path.substr(prefix.size(), path.size() - prefix.size() - extension.size());
        if (language == requested || !text_database_path(language)) continue;
        if (language == "english") return language;
        if (!found || language < *found) found = language;
    }
    return found;
}
} // namespace

core::Result<TextDatabase> load_text_database(const vfs::Vfs& filesystem,
                                              const std::string_view logical_path) {
    auto record = filesystem.stat(logical_path);
    if (!record) return core::Result<TextDatabase>::failure(record.error());
    if (record.value().size > text_database_max_bytes) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::text_database_layout);
        diagnostic.severity = core::Severity::error;
        diagnostic.message = "text database exceeds 512 MiB safety limit before read";
        diagnostic.logical_path = record.value().canonical_path;
        diagnostic.source_id = record.value().source_id;
        return core::Result<TextDatabase>::failure(std::move(diagnostic));
    }
    auto bytes = filesystem.open(logical_path);
    if (!bytes) return core::Result<TextDatabase>::failure(bytes.error());
    return load_text_database(bytes.value(), assets::source_from(record.value()));
}

core::Result<TextDatabase> load_language_text_database(const vfs::Vfs& filesystem,
                                                       const std::string_view language) {
    auto path = text_database_path(language);
    if (!path) return core::Result<TextDatabase>::failure(path.error());
    const std::string requested = folded_language(language);
    auto loaded = load_text_database(filesystem, path.value());
    if (!loaded) {
        // ML-43: only a missing file moves on to another language. One that is there and cannot be read stays an error.
        if (loaded.error().code != vfs::diagnostic_codes::not_found) return loaded;
        const auto other = installed_language(filesystem, requested);
        if (!other) return loaded;
        auto fallback = load_text_database(filesystem, text_database_path(*other).value());
        if (!fallback) return fallback;
        auto& database = fallback.value();
        core::Diagnostic note;
        note.code = std::string(diagnostic_codes::text_language);
        note.severity = core::Severity::warning;
        note.message = "no text file for the language '" + std::string(language) + "' is installed; the texts are those of '" + *other + "'";
        note.logical_path = database.source.logical_path;
        note.source_id = database.source.source_id;
        core::degradation::record(note.code, core::degradation::source_for_session_layer(database.source.layer_id),
            database.source.logical_path, note.message);
        database.diagnostics.push_back(std::move(note));
        apply_texts(database, layered_texts(filesystem.display_files(), *other, database.diagnostics));
        loaded = std::move(fallback);
    }
    auto& database = loaded.value();
    const auto& files = filesystem.display_files();
    apply_texts(database, layered_texts(files, requested, database.diagnostics));
    if (requested != "english") {
        auto english = layered_texts(files, "english", database.diagnostics);
        std::erase_if(english, [&](const auto& text) { return database.find(text.first) != nullptr; });
        apply_texts(database, english);
    }
    return loaded;
}

core::Result<std::shared_ptr<const TextDatabase>> shared_language_text_database(const vfs::Vfs& filesystem,
                                                                                const std::string_view language) {
    using Result = core::Result<std::shared_ptr<const TextDatabase>>;
    struct Source {
        vfs::AssetRecord record;
        vfs::SourceStamp stamp;
        bool operator==(const Source& other) const {
            return record == other.record && stamp.container == other.stamp.container
                && stamp.container_size == other.stamp.container_size && stamp.container_mtime == other.stamp.container_mtime
                && stamp.entry_offset == other.stamp.entry_offset;
        }
    };
    struct Last {
        std::vector<Source> sources; // the language file, then the lists load_language_text_database reads
        std::shared_ptr<const TextDatabase> data;
    };
    static std::mutex mutex;
    static Last last;
    auto named = text_database_path(language);
    if (!named) return Result::failure(named.error());
    const auto record = filesystem.stat(named.value());
    if (!record) { // ML-43: the texts of another language, or the error. They are not kept: a file of this language may come.
        auto other = load_language_text_database(filesystem, language);
        if (!other) return Result::failure(other.error());
        return Result::success(std::make_shared<const TextDatabase>(std::move(other).value()));
    }
    std::vector<Source> sources;
    bool stamped = true;
    const auto add = [&](const vfs::Vfs& files, const vfs::AssetRecord& found) {
        if (auto stamp = files.source_stamp(found)) sources.push_back({found, std::move(*stamp)});
        else stamped = false;
    };
    add(filesystem, record.value());
    const auto& files = filesystem.display_files();
    const auto add_lists = [&](const std::string_view name) {
        if (const auto lists = text_lists(files, name)) for (const auto& list : lists.value()) add(files, list);
    };
    const auto folded = folded_language(language);
    add_lists(folded);
    if (folded != "english") add_lists("english");
    // Held across the load: a second asker of the same files waits for this one instead of loading them again.
    const std::lock_guard lock(mutex);
    if (stamped && last.data && last.sources == sources) return Result::success(last.data);
    auto loaded = load_language_text_database(filesystem, language);
    if (!loaded) return Result::failure(loaded.error());
    auto data = std::make_shared<const TextDatabase>(std::move(loaded).value());
    if (stamped) last = {std::move(sources), data};
    return Result::success(std::move(data));
}

} // namespace eawr::data::ui
