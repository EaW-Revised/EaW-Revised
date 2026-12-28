#pragma once
// A read-edit-replace of one small text file that another process may write at any time (#5472).
#include "eawr/platform/ui_files.hpp"

#include <optional>
#include <string>

namespace eawr::mods_service {

enum class FileEditResult {
    saved,
    unreadable, // the file exists but cannot be read
    refused,    // `edit` returned nothing; the file was not changed
    contended,  // the file kept changing between the read and the replacement; it was not changed
    failed,     // the temporary file or the replacement failed
};

class TextEdit {
public:
    // Gets the file's bytes (nothing when it does not exist) and returns the new bytes, or nothing to stop.
    [[nodiscard]] virtual std::optional<std::string> apply(const std::optional<std::string>& original) = 0;
    // For tests: runs after the temporary file is written and before the target is read again.
    virtual void before_check() {}

protected:
    ~TextEdit() = default;
};

inline constexpr unsigned kFileEditAttempts = 5;

// Writes the edited text to `temporary` and renames it over `target`. Just before the rename the target is read again:
// when it no longer holds the bytes that were edited, the whole edit starts over from the new bytes, at most
// kFileEditAttempts times. This narrows the window in which another writer's change is lost to the time between that
// second read and the rename; only a lock shared with the game would close it.
[[nodiscard]] FileEditResult edit_text_file(const platform::Path& target, const platform::Path& temporary,
                                            TextEdit& edit);

} // namespace eawr::mods_service
