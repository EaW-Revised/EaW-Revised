// The mounted-filesystem entry points of the text database. Apart from text_database.cpp so that a program without a
// VFS (the mods service) can decode a .dat from bytes with the same reader.
#include "eawr/data/ui/text_database.hpp"
#include "eawr/vfs/vfs.hpp"

namespace eawr::data::ui {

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
    return load_text_database(filesystem, path.value());
}

} // namespace eawr::data::ui
