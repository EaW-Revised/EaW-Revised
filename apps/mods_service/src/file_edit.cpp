#include "file_edit.hpp"

#include <fstream>
#include <system_error>

namespace eawr::mods_service {

namespace fs = std::filesystem;

namespace {
struct Content final {
    std::optional<std::string> text; // empty when the file does not exist
    bool readable{true};
};

Content read(const fs::path& file) {
    Content content{platform::read_text_file(file)};
    if (!content.text) {
        std::error_code error;
        content.readable = !fs::exists(file, error) && !error;
    }
    return content;
}

bool write(const fs::path& file, const std::string& text) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output << text;
    output.close();
    return static_cast<bool>(output);
}
} // namespace

FileEditResult edit_text_file(const fs::path& target, const fs::path& temporary, TextEdit& edit) {
    std::error_code error;
    auto result = FileEditResult::contended;
    for (unsigned attempt = 0; attempt < kFileEditAttempts; ++attempt) {
        const auto original = read(target);
        if (!original.readable) { result = FileEditResult::unreadable; break; }
        const auto updated = edit.apply(original.text);
        if (!updated) { result = FileEditResult::refused; break; }
        if (!write(temporary, *updated)) { result = FileEditResult::failed; break; }
        edit.before_check();
        const auto current = read(target);
        if (!current.readable || current.text != original.text) continue;
        fs::rename(temporary, target, error);
        result = error ? FileEditResult::failed : FileEditResult::saved;
        break;
    }
    fs::remove(temporary, error);
    return result;
}

} // namespace eawr::mods_service
