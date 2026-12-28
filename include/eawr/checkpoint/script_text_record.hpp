#pragma once

#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The script text record of a galaxy save (optional section 0x8006, docs/checkpoint-format.md): the text of the mod scripts the
// campaign's story and objects run, so that a later version can let a running script finish after a mod update changed its file.
// Scripts of the original game are named without their text. No loader reads the record: it is outside the state hash and the
// capture commitment, a save without it loads as before, and a damaged one never refuses a load.
namespace eawr::checkpoint {

enum class ScriptTextOrigin : std::uint8_t {
    stored = 1,        // the text is in the record
    original_game = 2, // the original game's own script, or a mod's copy that is the same program
    too_large = 3,     // over a size limit; a text is never cut
    compiled = 4,      // compiled code outside the game's archives, which no host runs
};
struct SavedScript {
    std::string path;
    std::uint8_t hosts{}; // script_host_story, script_host_object (name_record.hpp)
    Digest program{};     // script::program_digest
    ScriptTextOrigin origin{ScriptTextOrigin::stored};
    std::shared_ptr<const std::string> text; // set exactly when stored; equal texts are one string after reading
    friend bool operator==(const SavedScript& a, const SavedScript& b) {
        return a.path == b.path && a.hosts == b.hosts && a.program == b.program && a.origin == b.origin
            && (a.text == b.text || (a.text && b.text && *a.text == *b.text));
    }
};
struct ScriptTextRecord {
    std::vector<SavedScript> scripts; // ascending path
    friend bool operator==(const ScriptTextRecord&, const ScriptTextRecord&) = default;
};

inline constexpr std::uint16_t script_text_record_version = 1;
// Before compression; a text several scripts share counts once.
struct ScriptTextLimits {
    std::size_t script{1024U * 1024U};
    std::size_t total{16U * 1024U * 1024U};
};

// Marks every script whose text does not fit as too_large, in path order; returns how many.
std::size_t apply_script_text_limits(ScriptTextRecord&, const ScriptTextLimits& = {});
// Fails on rows out of order, a row without a host, compiled code as a text, and texts over the limits.
[[nodiscard]] core::Result<Section> encode_script_text_record(const ScriptTextRecord&);
// Null when the save has none. A damaged record or an unknown version fails; only a caller that asked for the texts sees it.
[[nodiscard]] core::Result<std::optional<ScriptTextRecord>> inspect_script_text_record(const Checkpoint&);

} // namespace eawr::checkpoint
