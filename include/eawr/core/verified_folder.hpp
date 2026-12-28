#pragma once

#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace eawr::core {

// A folder below a trusted root (the player's user-data folder) that was entered one level at a time without following a
// symbolic link or junction, and that stays the same folder for as long as this object lives (#9455). On Linux every
// operation is relative to the open folder, so swapping a level for a link afterwards redirects nothing. On Windows every
// level is held open without delete sharing, so no level can be renamed or replaced meanwhile.
// File names are single components. No operation follows a link at the name itself.
class VerifiedFolder final {
public:
    enum class Missing { fail, create };
    struct Entry {
        std::filesystem::path name;
        bool regular{};
    };

    // The root may itself be reached through links: it is the caller's choice. `parts` may not.
    [[nodiscard]] static std::optional<VerifiedFolder> enter(const std::filesystem::path& root,
        std::initializer_list<std::string_view> parts, Missing missing, std::error_code& error);
    [[nodiscard]] std::optional<VerifiedFolder> child(std::string_view part, Missing missing, std::error_code& error) const;

    // For messages, and for callers that only need to know where the folder is.
    [[nodiscard]] const std::filesystem::path& path() const noexcept;

    [[nodiscard]] std::optional<std::string> read_text(const std::filesystem::path& name, std::error_code& error) const;
    // Writes a new file beside the target and moves it over the target: readers see the old bytes or the new ones.
    [[nodiscard]] std::error_code replace(const std::filesystem::path& name, std::string_view bytes) const;
    [[nodiscard]] std::error_code erase(const std::filesystem::path& name) const;
    [[nodiscard]] bool regular_file(const std::filesystem::path& name) const;
    // Every entry or an error; never a partial listing without one.
    [[nodiscard]] std::error_code list(std::vector<Entry>& entries) const;

    // enter() and child() fail with this when a level is a link or junction.
    [[nodiscard]] static std::error_code redirected() noexcept {
        return std::make_error_code(std::errc::too_many_symbolic_link_levels);
    }

    // Test seam: called with the operation ("read", "replace", "erase" or "list") after the folder was verified and
    // before the operation touches it, to swap folders at the moment that matters. Null in the game.
    using TestHook = void (*)(std::string_view operation, const std::filesystem::path& folder);
    static void set_test_hook(TestHook hook) noexcept;

private:
    struct Level;
    [[nodiscard]] static std::optional<VerifiedFolder> open_root(const std::filesystem::path& root, std::error_code& error);
    explicit VerifiedFolder(std::shared_ptr<const Level> level) noexcept : level_(std::move(level)) {}
    std::shared_ptr<const Level> level_;
};

} // namespace eawr::core
