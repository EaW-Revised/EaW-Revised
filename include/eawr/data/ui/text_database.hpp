#pragma once

// Localised text database (MasterTextFile_<LANGUAGE>.dat), rules UI-T1 to
// UI-T5 in docs/ui/ui-layer.md. Engine-free: values stay UTF-16 as stored.

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data::ui {

namespace diagnostic_codes {
inline constexpr std::string_view text_database_layout = "EAWR-UI-0101";
inline constexpr std::string_view text_database_record = "EAWR-UI-0102";
inline constexpr std::string_view text_duplicate_key = "EAWR-UI-0103";
inline constexpr std::string_view text_missing_key = "EAWR-UI-0104";
inline constexpr std::string_view text_language = "EAWR-UI-0105";
inline constexpr std::string_view text_list_line = "EAWR-UI-0106";
inline constexpr std::string_view text_list_replaced = "EAWR-UI-0107"; // information: a stronger list set the text again
} // namespace diagnostic_codes

struct TextEntry final {
    std::uint32_t crc{};
    std::string key;
    std::u16string value;
};

// Every record index (file order) of a key stored more than once.
struct TextDuplicate final {
    std::string key;
    std::vector<std::size_t> records;
    bool values_equal{};
};

struct TextDatabase final {
    assets::Source source;
    // File order. Keys are exact bytes: `crc` is the stored value, which normally is the
    // CRC over the key as stored; keys that differ only in case are distinct records.
    std::vector<TextEntry> entries;
    // MasterTextFile is sorted by CRC; CreditsText is in display order.
    bool sorted_by_crc{};
    std::vector<TextDuplicate> duplicates;
    // One warning per duplicated key.
    std::vector<core::Diagnostic> diagnostics;
    // Record indices ordered by (crc, file index); built by the loader.
    std::vector<std::uint32_t> crc_order;

    // Exact key; among duplicates the first record in file order wins (UI-T2,
    // open until observed). A record whose key does not hash to its stored CRC
    // answers to any key with that CRC (UI-T5).
    [[nodiscard]] const TextEntry* find(std::string_view key) const noexcept;
};

// Resolves keys for display (UI-T3): a missing key renders as its own text
// and records one diagnostic the first time it is asked for.
class TextLookup final {
public:
    explicit TextLookup(const TextDatabase& database) noexcept : database_(&database) {}

    [[nodiscard]] std::u16string text(std::string_view key);
    // Whether the key resolves (database or built-in text), without recording a diagnostic.
    [[nodiscard]] bool contains(std::string_view key) const noexcept;
    [[nodiscard]] const std::vector<core::Diagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }

private:
    const TextDatabase* database_;
    std::set<std::string, std::less<>> missing_;
    std::vector<core::Diagnostic> diagnostics_;
};

// A submod's text list (docs/submod-patches.md): UTF-8, one `KEY = text` per line, `#` starts a note line, `\n` in a text
// is a line break and `\\` a backslash.
struct TextList final {
    std::map<std::string, std::u16string, std::less<>> texts;
    // One warning per line that is skipped: no `=`, no key, not UTF-8, or a key the list already has.
    std::vector<core::Diagnostic> diagnostics;
};
[[nodiscard]] TextList read_text_list(std::string_view text, const assets::Source& source);
// Changes the texts the database has and adds the others. A key stored more than once changes in every record.
void apply_texts(TextDatabase& database, const std::map<std::string, std::u16string, std::less<>>& texts);

// Where a submod keeps its text lists, as a canonical path: `<language>.txt`.
inline constexpr std::string_view text_list_folder = "data/eawr/text/";

// CRC-32 (IEEE 802.3, reflected, as zlib) over the key bytes exactly as given.
[[nodiscard]] std::uint32_t text_key_crc(std::string_view key) noexcept;

// ML-50: FoC's debug build expects every text below 4096 UTF-16 units and every key below 4096 bytes. Longer ones are
// kept here and named in one warning per file, as is a file without records.
inline constexpr std::uint32_t text_original_length_limit = 4096U;

// The largest text database the loaders read.
inline constexpr std::size_t text_database_max_bytes = 512U * 1024U * 1024U;

// UI-T4: Data/Text/MasterTextFile_<LANGUAGE>.dat. The language is one word of
// ASCII letters (for example ENGLISH or German); anything else is rejected.
[[nodiscard]] core::Result<std::string> text_database_path(std::string_view language);

[[nodiscard]] std::string to_utf8(std::u16string_view text);

[[nodiscard]] core::Result<TextDatabase> load_text_database(
    std::span<const std::byte> bytes, assets::Source source);
[[nodiscard]] core::Result<TextDatabase> load_text_database(
    const vfs::Vfs& filesystem, std::string_view logical_path);
// The language file of the strongest layer that has one, with the text lists of every layer over it: a stronger list wins, and
// a text only English.txt has is used when the language has none. The lists are display only (Vfs::display_files()).
// ML-43: a language with no file installed takes the English file, else another installed one (alphabetical, project order),
// and says so in one text_language warning; `source` names the file read. The file is taken whole: a key it lacks is
// missing, never filled from a weaker layer's file. A file that is installed but damaged is an error, not a missing one.
[[nodiscard]] core::Result<TextDatabase> load_language_text_database(
    const vfs::Vfs& filesystem, std::string_view language);
// load_language_text_database, loaded once and shared by everyone who asks for it: the last load is kept, keyed by the
// mounted record and Vfs::source_stamp() of the language file and of every text list over it (so an edited, added or left
// out list, or another mod's file, loads anew), never by an address. A preparation view (no stamp) loads afresh each time.
// A refusal is not kept.
[[nodiscard]] core::Result<std::shared_ptr<const TextDatabase>> shared_language_text_database(
    const vfs::Vfs& filesystem, std::string_view language);

} // namespace eawr::data::ui
